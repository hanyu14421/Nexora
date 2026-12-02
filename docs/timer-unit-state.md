# Timer Unit Scheduling State

Audited for issue #10 through the public `nx_timer_unit_parse_file()` /
`nx_timers_load_dir()` / `nx_timers_start()` / `nx_timers_poll_async()` path.

## Covered fixtures

- `OnBootSec=0` becomes due on the first poll and submits `nx_manager_start()`.
- `OnActiveSec=10ms` uses the Timer startup baseline and becomes due inside a
  60 ms poll.
- `OnUnitActiveSec=0` observes a real Manager service transition to RUNNING and
  then produces one due event.
- `OnCalendar=daily` is not due immediately; `nx_timers_next_delay_ms()` is
  positive and a zero-timeout poll returns `due=false`.
- Two due timers are returned one per poll; the event carries the service name
  without the `.service` suffix.
- `nx_timers_stop_with_manager()` makes polling fail closed; `nx_timers_start()`
  rearms the same fixture and the Boot trigger becomes due again.

Each fixture has two real service/timer unit files in a private directory.
Services are `Type=simple` `/bin/sleep 1`, stopped during teardown.

## Boundary

- The target chooses one of six fixed fixtures; arbitrary timer text remains
  covered by `nx-fuzz-timer-config`.
- It does not read or write Timer runtime records directly. Manager acceptance,
  job creation and service state are reached through public APIs.
- Elapsed-time and calendar rollback/persistence are covered by existing
  `test_timer_*` integration tests, not by this short campaign.
- GCC ASan/UBSan evidence is not a Clang libFuzzer campaign.
