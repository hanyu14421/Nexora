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
- `nx-fuzz-fdholder-dump` now drives the production client transaction
  `nx_fdh_getdump_io()` over real socketpairs with a scripted holder. Input
  selects capacity and one of eleven reply/stream modes, including legal
  empty/single dumps, zero chunk with nonzero total, chunk over total, missing
  final chunk, short buffer, error reply, truncated header, close between
  header and data, malformed record, a valid record followed by a malformed record that still
  carried its own FD, and oversized frame length. Every failure is followed by
  a legal dump on a fresh socketpair.
- The harness checks the delivered descriptors with `fstat()` and
  `S_ISFIFO`, not only an FD count, so an equal count with a wrong target
  cannot silently pass. It still does not compare `/proc/self/fd` symlink
  identities or prove that a specific descriptor was not recycled.
- Not covered: header magic/version and reserved flags, because this wire
  header has no magic/version/flags fields (reply + chunk + total only).
  Declared length smaller than the actual record, duplicate/out-of-order chunk
  indexes and integer overflow in the record accumulator are also not modeled;
  the server sends a single chunk, so the client does not currently receive
  chunk sequence numbers.
- This is a GCC ASan/UBSan random-driver result, not a libFuzzer campaign;
  Clang is unavailable in this environment.
