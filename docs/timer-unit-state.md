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

## Manager lifecycle boundaries

- `nx_timers_stop_with_manager()` closes every live Timer producer generation
  through the Manager before clearing runtimes; Manager shutdown calls it, so a
  shutdown cannot leave an open Timer producer identity behind.
- A Timer unit is not removed from a running `nx_timers` by reload: reload while
  started is rejected with `NX_ERR_CONFLICT`, preserving the existing producer
  and unit count until an explicit stop.
- Multiple timers may target the same service. Each occurrence goes through
  `nx_manager_start_request()`; an occurrence that finds the service already
  running under another activation is reported as
  `NX_START_ALREADY_RUNNING_OTHER`, not as a start failure, and does not rewrite
  the persistent stamp.
- A failed/queued-rejected start leaves the Timer runtime state intact; persistent
  calendars keep the occurrence pending and retry through the commit path rather
  than advancing the stamp.

### Removing / replacing a Manager lifetime

`nx_manager_load_dir()` is the unit-replacement path. It is rejected while any
Timer producer is open, while any accepted request is active, or while any
service still owns a process/job/containment. After
`nx_timers_stop_with_manager()` closes producers, the closed producer records
are retired history and no longer block replacement. A replacement manager
gets a new manager incarnation, so references from the old lifetime (including
old producer refs and request tokens) cannot reach the new services.

`test_timer_manager_remove.c` covers the sequence: replacement rejected with a
live producer, stop closes the producer, replacement removes `a` and installs
`b`, a Timer still referencing removed `a` fails `NX_ERR_NOT_FOUND` on start,
then a second replacement reinstalls `a` and creates a new-lifetime producer;
old start and close refs are rejected without touching the new generation.
