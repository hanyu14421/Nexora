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
- `nx_event_quit()` sets a loop-generation stop flag. The current
  `dispatch_ready()` batch, including other ready timers, and the following
  `dispatch_defers()` pass still run. After `nx_event_run()` returns, further
  explicit `nx_event_run()` calls return 0 without dispatching; sources may
  still be registered, but they stay dormant. `nx_event_loop_run()` clears the
  flag on entry and is the supported way to start a fresh generation.
- `nx_event_source_free()` disarms and closes an owned timerfd exactly once.
  Repeated free is rejected by `used=false`; the fd count returns to baseline
  after create/free cycles.

## Covered by

- `fuzz/event_timer.c`: one-shot, periodic coalescing, re-arm/free-recreate of a
  ready timer, IO callback deleting a ready timer, quit with ready timers and
  defer, and timerfd baseline.
- `tests/integration/test_event_timer_reentry.c`: the same high-risk sequences,
  post-quit terminal-run behavior, dispatch of a fresh generation through
  `nx_event_loop_run()`, and periodic-to-one-shot re-arm cancellation.
- `tests/unit/test_nx_event.c`: existing one-shot rearm and old-ready
  suppression coverage.

## Gaps

- No real wall-clock accuracy or long-period timer campaign; delays are 1–2 ms.
- `nx_event_free(loop)` from a callback remains unsupported.
- GCC ASan/UBSan evidence is not a Clang libFuzzer campaign.

## Clock bases and suspend

`nx_timer_now_mono_us()` uses `CLOCK_MONOTONIC` for deadlines,
`nx_timer_now_boot_us()` uses `CLOCK_BOOTTIME` for the jump baseline, and wall
time is used only for Calendar/`OnCalendar=` conversions and clock-jump
comparison.

`nx_timer_detect_clock_changes_with_boot()` compares wall delta against boot
delta to decide whether `OnClockChange=` fired. A normal suspend/resume advances
wall and boot together while monotonic advances only by the short awake time;
the Calendar deadline is rebased but `OnClockChange=` is not scheduled. A real
wall jump advances wall without boot and still schedules the change trigger.
The compatibility wrapper without a boot sample preserves the old
"wall versus monotonic" behavior for callers that only have one clock.

`test_timer_runtime_extra.c` pins a five-second suspend: wall and boot advance
five seconds, monotonic advances one, the Calendar deadline rebases, and
`OnClockChange=` stays unscheduled.

## Reload while started

`nx_timers_load_dir()` rejects a reload when `timers->started` is true with
`NX_ERR_CONFLICT`. A reload re-runs `nx_timers_init()` and would drop live Timer
producer generations, so the caller must stop with the Manager first.
`test_timer_reload_guard.c` verifies the rejected reload leaves the unit and
runtime untouched, then allows a reload after `nx_timers_stop_with_manager()`.
