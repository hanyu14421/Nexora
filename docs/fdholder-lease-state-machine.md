# FD Holder consume-with-ACK lease state machine

This document is the audit before implementing `fdholder-lease` fuzzing. The
state table is derived from `src/activation/fdholder.c`, `fdholder-entry.c`,
`fdholder-dump.c` and `fdholder-owner.c`; every transition below has a
deterministic test in `tests/unit/test_fdholder_lease_states.c`.

## States

| State | Meaning | Visible to list/getdump? | Owns descriptor? |
|---|---|---|---|
| `FREE` | slot unused | no | no |
| `STORED` | committed entry, optional entry TTL | yes | yes |
| `LEASED` | consume sent, token outstanding | no | yes, plus client dup |

A slot always has a non-zero `generation`. A lease has a separate non-zero
`lease_token`; token exhaustion (`UINT32_MAX`) fails closed instead of wrapping.

## Transition table

| # | From | Event | Guard | Action | To |
|---|---|---|---|---|---|
| 1 | FREE | store / store_many / setdump | free slot or replaceable id | take fd, new generation | STORED |
| 2 | STORED | store same id | `replace=true` and not leased | close old fd, new generation | STORED |
| 3 | STORED | store same id | leased | `EBUSY`, nothing changes | LEASED |
| 4 | STORED | retrieve peek | not leased | send fd duplicate; entry unchanged | STORED |
| 5 | STORED | retrieve consume | not leased, token available | send fd + token, set `lease_ms=now+60s` | LEASED |
| 6 | STORED | retrieve consume | `lease_seq==UINT32_MAX` | `EOVERFLOW`, no send, no lease | STORED |
| 7 | STORED | retrieve consume | sendmsg fails | `EIO`, no lease | STORED |
| 8 | LEASED | retrieve (any mode) | leased | `EBUSY`, no send | LEASED |
| 9 | LEASED | ACK exact token, `now < lease_ms` | token matches | close holder fd, clear slot | FREE |
| 10 | LEASED | ACK exact token, `now >= lease_ms` | token matches but late | clear lease, return `ENOENT` | STORED |
| 11 | LEASED | ACK unknown / replayed / zero | no match or malformed | `ENOENT` / `EPROTO`, nothing changes | LEASED |
| 12 | LEASED | lease expiry | `now >= lease_ms`, entry TTL not due | clear lease/token/deadline | STORED |
| 13 | LEASED | entry TTL expiry | `now >= expires_ms` | close fd, clear slot (lease loses) | FREE |
| 14 | STORED | entry TTL expiry | `now >= expires_ms` | close fd, clear slot | FREE |
| 15 | STORED | delete | not leased | close fd, clear slot | FREE |
| 16 | LEASED | delete | leased | `EBUSY` | LEASED |
| 17 | LEASED | setdump replacing id | leased | precheck rejects whole frame `EBUSY` | LEASED |
| 18 | any | drain | listener open | close listener only; entries and leases survive | same |
| 19 | LEASED | drained? | listener closed, lease outstanding | `false`; expiry may make it `true` | LEASED/STORED |
| 20 | any | close | — | close every stored/leased fd; path cleanup; reset holder | FREE |

## Invariants

1. At most one of holder/client owns the "same" descriptor at a time; the
client receives a `dup`, so ACK and holder close are independent.
2. A leased entry is never listed, exported by getdump, replaced by store or
setdump, or deleted.
3. ACK commits only the exact live token, exactly once; late ACK is a rollback
and cannot turn an expired lease into a commit.
4. Lease expiry is rollback, not deletion. Entry TTL expiry is deletion and
wins over a live lease.
5. `drain` never drops an unacknowledged lease; `close` is shutdown and may
close both copies' holder-side descriptor.
6. Entry generation is fresh on every store/replace and survives lease
rollback; lease token is independent of generation and never wraps.
7. A failed send leaves state unchanged. SCM_RIGHTS is all-or-nothing, so a
successful `sendmsg` is the only point where the client copy exists.
8. ACK versus lease expiry is serialized by the holder loop. The first
transition wins; after rollback the token is invalid. Checking a final lease
count alone is not sufficient.

## Deterministic scenarios added

`tests/unit/test_fdholder_lease_states.c` drives the production
retrieve/ACK/expire handlers over real socketpairs and a injected monotonic
clock (`nx_fdh_set_clock`). It does not write `leased`, `lease_token` or
`lease_ms` directly.

- wrong token, zero token, replayed ACK and replayed commit;
- TTL rollback restores list/retrieve visibility and keeps the fd open;
- delayed ACK at the exact deadline is rejected;
- entry TTL during a lease frees the slot and makes ACK stale;
- drain waits for a lease, then succeeds after expiry;
- close while leased closes the holder copy but leaves the client fd valid;
- two leases commit independently.

## Remaining audit gaps before `fdholder-lease` fuzz

- The public client API only exposes auto-ACK consume; the token and delayed
ACK are protocol-internal. Fuzzing delayed ACK needs the internal retrieve/ACK
handlers over a real socketpair, or a new public lease handle API.
- List/getdump hiding a live lease is not yet exercised at the wire level;
setdump atomic rejection is covered in `test_fdholder_atomic.c`.
- Multi-fd `store_many` combined with a lease is not yet covered.
- Token lookup is global to the holder, not bound to the connection that
received it. This is acceptable only if tokens are treated as unguessable
capabilities; a cross-connection ACK with a known token currently commits.
That needs an explicit design decision before calling it a security boundary.
- The clock seam is test-only; no production API exposes lease TTL.

`fdholder-dump` now has its own deterministic audit in
`docs/fdholder-dump-state.md`, following the lease table.

## ACK token identity

The ACK token is currently a holder-global bearer value. Connection binding,
token generation and replay behavior are tracked separately in
`docs/fdholder-lease-token-audit.md`; the Dump work does not change them.
