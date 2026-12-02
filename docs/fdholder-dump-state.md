# FD Holder dump state audit

`nx_fdh_handle_getdump()` is a pure read of the holder's committed, non-leased
entries. This audit follows the lease state table and is intentionally
deterministic before adding `fdholder-dump` fuzzing.

## Contract

- A dump never changes `used`, `leased`, `lease_token`, `lease_ms`,
  `expires_ms`, `fd` or `generation`.
- Leased entries are omitted exactly like list; an ACK or lease rollback can
  change what a later dump contains, but cannot change a snapshot already sent.
- Entry TTL expiry is applied before the request in the production
  `nx_fdholder_step()` loop; a holder already holding a due entry will omit it
  only after `nx_fdh_expire_entries()` runs.
- The response is a 9-byte header with chunk/total counts, then one data frame
  containing `(deadline, id)` records and all descriptors. `SCM_RIGHTS` gives
  the client distinct descriptors; the holder retains its own.
- A short client buffer (`cap`) is an error, not a partial success: the client
  closes every received descriptor and returns `NX_ERR_OVERFLOW`.
- Empty, one-entry, multi-entry and expired-entry snapshots are valid; the
  header total must match the number of decoded records.

## Deterministic coverage added

`tests/unit/test_fdholder_dump_state.c` drives the production getdump handler
over real socketpairs:

- empty holder returns header total zero and no data frame;
- two entries dumped twice give identical ids/count, and the holder's fd,
  generation and expiry fields are unchanged;
- a live lease is omitted; ACK removes it and the next dump does not contain it;
- an already-due entry is absent after `nx_fdh_expire_entries()`, while the
  non-expired entry remains.

## Remaining gaps

- The race between a dump and an ACK/TTL transition is serialized by the
  single holder loop. A concurrent test would only exercise the loop ordering,
  not a second snapshot thread; no such thread exists in production.
- Client-side truncated responses and `cap` overflow are partly covered by the
  integration dump test; a dedicated malformed-header test is still pending.
- `fdholder-dump` fuzzing should feed bounded header/payload combinations to
  the production frame decoder and handler; it must not synthesize holder
  entries. That remains planned.
