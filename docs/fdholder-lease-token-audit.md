# FD Holder Lease ACK Token Audit

Status: open security design item. This document is deliberately separate from
the Dump read-only work; the Dump target does not change ACK semantics.

## Observed contract today

- `nx_fdh_handle_ack()` looks up the lease by token across the whole holder.
  It has no connection argument and therefore cannot tell which socket
  supplied the token.
- The server also accepts a top-level `'A'` command on any accepted connection.
- Tokens are 32-bit and assigned by a monotonic counter starting at 1.
  Possession of a valid token is sufficient to commit the lease.
- Public `nx_fdholder_retrieve()` ACKs on the same connection and does not
  expose the token, so the normal client cannot perform a delayed ACK. A
  hand-written peer can.
- Lease lifetime is `NX_FDHOLDER_LEASE_MS` (60 s), and the entry TTL can
  expire first.

The unit test `nx_test_ack_token_is_bearer` pins the current observable
behavior: a second socketpair that never received the FD can commit with the
same token. The test exists so a future connection-binding change is a
deliberate contract change, not an accident. It is not evidence that a
sequential 32-bit token is a strong credential.

## Why this is a separate item

The token is a bearer credential in the current protocol. Two properties are
independent:

1. **Unpredictability** — a sequential 32-bit value is easy to guess and
   exhaust within the TTL.
2. **Connection binding** — even a random token can be replayed by any peer
   that observes or obtains it, because ACK is not tied to the socket that
   received the FD.

Dump is read-only and does not create leases, so changing Dump cannot fix
either property. Any fix needs an explicit protocol/authorization decision.

## Options

### A. Keep bearer semantics, strengthen the token

- Generate tokens from a CSPRNG, never a counter.
- Reject reused token values while a lease is live.
- Add per-connection and per-holder ACK rate limiting.
- Document that a token is a bearer capability and must be protected like one.

This preserves delayed ACK on a new connection, but still allows any peer that
learns the token to commit. A 32-bit random token has limited margin at high
lease rates.

### B. Bind ACK to the receiving connection

- Record the connection identity (or a per-connection nonce) when the FD is
  delivered, and require ACK from that connection.
- Reject top-level `'A'` on connections that never received the FD.
- Keep a separate, explicitly authenticated session mechanism if delayed ACK
  from a new connection is a real requirement.

This closes token replay by an unrelated peer. It changes the handler shape
(`nx_fdh_handle_ack` needs connection context) and the tests that currently
call it as a connection-free function.

### C. Hybrid

- Bind the normal ACK to the delivery connection.
- Allow a distinct "recover" operation, authenticated by a separate secret,
  for delayed ACK after reconnect.
- Never let the recover path silently reuse the delivery token.

## Recommendation

Treat the current behavior as a finding, not a finished security contract.
Before exposing FD Holder to untrusted peers, choose B for the default path. If
delayed ACK is required, add C rather than weakening B. If A is chosen for
compatibility, replace the counter with a CSPRNG and document the residual
bearer risk.

## Follow-up checks

- Add a deterministic test that fails if a new connection can ACK without an
  explicit recover credential once B is implemented.
- Verify the top-level `'A'` dispatch independently of the holder-global
  handler.
- Check token width, generation, collision handling, and rate limits under the
  60 s lease window.
- Re-run the Lease state machine tests after any handler signature change.
