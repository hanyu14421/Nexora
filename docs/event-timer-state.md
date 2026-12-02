# Event Timer Dispatch State

Audited for issue #10 against the real `nx_event_add_timer()` /
`nx_event_run()` path.

## Observed contract

- A one-shot timer is disarmed (`timer_armed=false`) before its callback runs.
  After the callback, `nx_event_run()` has no waitable source and returns 0
  until the caller re-arms it.
- A periodic timer may have many kernel expirations accumulated in its timerfd.
  One ready record still produces at most one callback per `nx_event_run()`;
  the read expires the fd and the callback count is not the kernel count.
- `nx_event_set_timer()` advances the source epoch. If a timer is already in a
  ready batch and another lower-priority IO callback re-arms it, the old ready
  record no longer matches and does not invoke the callback.
- Freeing a timer that is already in the ready batch removes its identity.
  A replacement timer created in the recycled slot, including one that receives
  the same numeric timerfd, is not reached by the old ready token.
- `nx_event_quit()` only sets a flag. The current `dispatch_ready()` batch,
  including other ready timers, and the following `dispatch_defers()` pass still
  run. `nx_event_loop_run()` observes the flag after `nx_event_run()` returns.
- `nx_event_source_free()` disarms and closes an owned timerfd exactly once.
  Repeated free is rejected by `used=false`; the fd count returns to baseline
  after create/free cycles.

## Covered by

- `fuzz/event_timer.c`: one-shot, periodic coalescing, re-arm/free-recreate of a
  ready timer, IO callback deleting a ready timer, quit with ready timers and
  defer, and timerfd baseline.
- `tests/integration/test_event_timer_reentry.c`: the same three high-risk
  sequences as deterministic regressions.
- `tests/unit/test_nx_event.c`: existing one-shot rearm and old-ready
  suppression coverage.

## Gaps

- No real wall-clock accuracy or long-period timer campaign; delays are 1–2 ms.
- `nx_event_free(loop)` from a callback remains unsupported.
- GCC ASan/UBSan evidence is not a Clang libFuzzer campaign.
