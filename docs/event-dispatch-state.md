# Event Dispatch Reentry State

Audited for issue #10 against `src/event/event.c`.

## Identity and stale readiness

- A source token is `(generation << 8) | index`. `token_source()` rejects an
  out-of-range index, an unused slot, or a generation mismatch.
- A ready record also carries the source `epoch`. Re-arming a timer, disabling,
  enabling, freeing or reusing a slot advances identity so an old readiness
  record cannot match a replacement object.
- `dispatch_ready()` tracks consumed ready records, scans priorities from
  `-64` to `63`, and revalidates token, `enabled`, `epoch` and priority before
  each callback. A callback that frees itself or another source therefore
  invalidates later entries instead of dereferencing them.
- `dispatch_defers()` re-scans the source table per priority and checks
  `used`, kind, `enabled`, `pending` and priority immediately before dispatch.
  It clears `pending` before invoking the callback, so a callback that frees or
  reuses its own slot is not dispatched twice from the same pending state.

## Covered reentry sequences

`fuzz/event_dispatch.c` and `tests/unit/test_nx_event.c` cover:

1. IO callback frees itself; the next run has no work and no UAF.
2. IO callback frees another source that was ready in the same batch; that
   source's callback never runs.
3. IO callback adds a new source; the new source is not injected into the
   current ready snapshot and fires once on the next readiness.
4. IO callback frees itself, closes its fd, and a new source receives the same
   numeric fd; the old token does not reach the replacement.
5. One source consumes two readiness rounds without duplicate free or double
   dispatch.
6. Defer callback frees itself and another pending defer, then adds a new defer
   in the recycled slot; only the new defer runs on the next round.
7. Socket cross-module: a real Unix listener is attached to `nx-event`; the
   callback closes the activation, reloads and rebinds the same path,
   reattaches, and a second client reaches only the new source. This is
   `tests/integration/test_event_socket_reentry.c`.

## Gaps

- `nx_event_quit()` finishes only the current ready batch and defer pass.
  Later explicit `nx_event_run()` calls are terminal (return 0 without dispatch)
  until `nx_event_loop_run()` clears the flag on entry for a new generation.
- Calling `nx_event_free(loop)` from a callback is not supported and is not
  fuzzed; only source destruction and `nx_event_quit()` are in scope.
- Timer expiration and re-arm races belong to the separate `event-timer`
  target.
- GCC ASan/UBSan driver results are not a libFuzzer campaign. A Clang campaign
  remains pending for this target.
