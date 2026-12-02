# Fuzz 2.0 Coverage Matrix

Baseline audited for issue #10.

- `main`: 32 registered targets, one unified build and a 20-minute-per-target
  campaign; `nx-fuzz-system` is the stage-2b system scenario target.
- `chatgpt-deep-ci`: the same target set with a 3-hour selected-target campaign
  and one-way import of the Main corpus bundle.
- Main owns the canonical corpus bundle; Deep owns the longer campaign. There
  is no separate “Fuzz 2.0” branch.

Status terms follow issue #10: `planned`, `implemented`, `smoke-tested`,
`campaign-tested`.

## Existing targets

| Target | Production entry | Input model | Status |
| --- | --- | --- | --- |
| `nx-fuzz-unit` | `nx_unit_parse_file()` via a temporary file | Arbitrary Unit file bytes, max 32 KiB | smoke-tested |
| `nx-fuzz-mountinfo` | `nx_mountinfo_parse()` | Arbitrary mountinfo text | smoke-tested |
| `nx-fuzz-cgroup` | `nx_cgroup_parse_self()`, `nx_cgroup_parse_mounts()` | Arbitrary `/proc` text | smoke-tested |
| `nx-fuzz-calendar` | `nx_calendar_parse()`, `nx_calendar_next()` | Calendar expression, fixed clock | smoke-tested |
| `nx-fuzz-fdholder-wire` | `nx_fdh_frame_recv()`, `nx_fdh_decode_deadline()` | s6-style frames over a bounded socketpair | smoke-tested |
| `nx-fuzz-lifecycle` | `nx_lifecycle_transition()`, event ring | Byte-coded state requests | smoke-tested |
| `nx-fuzz-timer-transitions` | `nx_timer_apply_transitions()` | Generated legal transition batches | smoke-tested |
| `nx-fuzz-event-bus` | `nx_event_bus_*()` | Publish/pop/peek/find operation log | smoke-tested |
| `nx-fuzz-ipc-command` | NXIPC command dispatcher | Byte-coded commands over in-memory Manager | smoke-tested |
| `nx-fuzz-socket-import` | Socket import and close path | Import flags and ownership sequences | smoke-tested |
| `nx-fuzz-recovery-requests` | `nx_runtime_request_recovery()` | Admission-gate state combinations | smoke-tested |
| `nx-fuzz-manager-tokens` | Manager Timer-producer/token registry | Register/close/ACK/generation/job log | smoke-tested |
| `nx-fuzz-manager-policy` | Restart policy and start-limit accounting | Exit and clock samples | smoke-tested |
| `nx-fuzz-system` | `nx_manager_load_dir()`; real Units/children; real Unix listener + nx-event; `OnActiveSec` Timer with injected clock; real FD Holder store/retrieve/list/getdump/delete; external SIGTERM fault; conditional PID/NET/MNT namespace probe; FD ledger | Bounded System operation sequence | stage-2b implemented; smoke-tested |

These targets are useful coverage, but `lifecycle`, `timer-transitions`,
`event-bus`, `ipc-command`, `socket-import`, `manager-tokens` and
`manager-policy` exercise models or internal seams rather than the complete
production call chains requested by issue #10. They remain as adjacent
coverage and do not replace the dedicated targets below.

## Issue #10 target mapping

| Issue target | Existing equivalent | Gap / action | Status |
| --- | --- | --- | --- |
| `nx-fuzz-unit-parser` | `nx-fuzz-unit` | Reuse; optionally align naming later | smoke-tested |
| `nx-fuzz-socket-config` | none | New pathname parser target | smoke-tested |
| `nx-fuzz-timer-config` | none | New pathname parser target | smoke-tested |
| `nx-fuzz-env-expand` | none | New bounded expansion target | smoke-tested |
| `nx-fuzz-mountinfo-parser` | `nx-fuzz-mountinfo` | Reuse | smoke-tested |
| `nx-fuzz-cgroup-parser` | `nx-fuzz-cgroup` | Reuse | smoke-tested |
| `nx-fuzz-calendar-parser` | `nx-fuzz-calendar` | Reuse | smoke-tested |
| `nx-fuzz-unit-directory` | none | New isolated `nx_unit_load_dir()` target | smoke-tested |
| `nx-fuzz-dependency-graph` | none | New public Unit/dependency-plan target | smoke-tested |
| `nx-fuzz-manager-lifecycle` | `nx-fuzz-lifecycle` partial | Public Manager start/stop/restart, sync and async, plus `start_all`; prepared group units avoid process spawn | smoke-tested |
| `nx-fuzz-manager-jobs` | `nx-fuzz-manager-tokens` partial | Public async job queue with nine units, duplicate stop/start and queue saturation; no internal job writes | smoke-tested |
| `nx-fuzz-manager-dependencies` | none | Prepared templates plus public Manager start/stop/restart/start_all and Graph/plan invariants | smoke-tested |
| `nx-fuzz-runtime-load` | none | Isolated mixed `.service`/`.socket`/`.timer` directory through the full `nx_runtime_load()` transaction; closes without starting listeners or services | smoke-tested |
| `nx-fuzz-runtime-reload` | none | Controlled fixed-endpoint reload: add/remove listener, malformed reject, unknown-service reject, cleanup | smoke-tested |
| `nx-fuzz-socket-unit` | `nx_socket_unit_parse_file()`, `nx_activation_load_dir/prepare` | Arbitrary parser bytes without bind plus fixed safe Unix templates: valid, empty/duplicate/too-many listeners, invalid numeric/Accept, unknown directive, prepare failure; parse/prepare/accept/close and path cleanup | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-socket-reload` | `nx_activation_reload()` | Private temp-dir configs; no-change/add/remove/reorder/rebuild, delivery policy, duplicate address, bind/parse failure, in-flight request, failed-then-success, repeated cycles; reused fd/generation, removed fd close and path unlink, new generation on rebuild, old listener survival, path cleanup and FD count | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-socket-activation` | none | Controlled Unix listener, Accept=yes/no packet ownership, rearm, generation-checked backpressure, close ordering | smoke-tested |
| `nx-fuzz-fdholder-wire` | `nx-fuzz-fdholder-wire` | Reuse | smoke-tested |
| `nx-fuzz-fdholder-dump` | `nx_fdh_getdump_io()`, production Dump client transaction | Scripted holder over real socketpairs; legal/empty/single Dump, chunk/total mismatch, short buffer, truncated header, mid-stream close, malformed record, trailing malformed record carrying an FD, oversized frame length; recovery after every failure | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-fdholder-lease` | `nx_fdh_handle_retrieve()`, `nx_fdh_handle_ack()`, `nx_fdh_expire_entries()` | Production retrieve/ACK/expire handlers over real socketpairs with an injected clock; ids, operation order, wrong tokens and TTL advances only | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-event-source` | `nx-fuzz-event-bus` partial | Covered jointly by `nx-fuzz-event-dispatch` for source lifetime; no separate binary | implemented jointly; GCC ASan/UBSan driver only |
| `nx-fuzz-event-dispatch` | `nx_event_add_io()`/`nx_event_add_defer()`, `nx_event_run()`, `nx_activation_attach_event()` | IO callback frees self/other, adds a source, reuses the same numeric fd, consumes repeated readiness; defer callback frees self/other and recycles its slot; real listener close/rebind inside callback | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-event-timer` | `nx_event_add_timer()`, `nx_event_run()`, `nx_event_set_timer()` | One-shot/periodic, kernel-expiration coalescing, ready-batch re-arm and free, IO deletion, quit with ready timers/defer, timerfd baseline | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-timer-unit` | `nx_timers_load_dir()`, `nx_timers_start()`, `nx_timers_poll_async()` with real Manager | Fixed OnBoot/OnActive/OnUnitActive/Calendar fixtures, one due event per poll, two due timers, stop/restart; no internal runtime writes | implemented; GCC ASan/UBSan driver only |
| `nx-fuzz-system` | `nx-fuzz-system` | Stage 2b uses real Manager, child processes, Unix listener + nx-event, Timer with injected clock, FD Holder round trip, external signal faults and conditional namespace probe; kernel cgroup proof remains | implemented / smoke-tested |

Current target set: 32 binaries on both Main and Deep. Main compiles them once
through the unified fuzz backend and runs each for 20 minutes; Deep imports the
Main corpus bundle and can run a selected target for 3 hours. Remaining work:
stage-3 process/namespace isolation and
campaign evidence columns for the newer targets.

## Coverage added in this pass

- `nx-fuzz-env-expand`: `nx_env_expand()`. Covers required/default/`$$` forms,
  bounded output, valid entry tables, `NULL` table with zero entries, and an
  invalid `NULL` table with non-zero entries. The invalid combination
  previously dereferenced `entries`; it now returns
  `NX_ERR_INVALID_ARGUMENT`, with a regression check in
  `tests/unit/test_unit_config.c`.
- `nx-fuzz-unit-directory`: `nx_unit_load_dir()` over an isolated temporary
  directory containing up to four `.service` files.
- `nx-fuzz-dependency-graph`: `nx_dependency_plan()` and
  `nx_dependency_plan_from_index()` over generated public `nx_unit` arrays.
  Dependency counts include 0, 1, 7, 8 and 9; count 9 is written only into the
  count field so an overflow must be rejected before reading the array.
- `nx-fuzz-socket-config`: `nx_socket_unit_parse_file()` through a temporary
  pathname.
- `nx-fuzz-timer-config`: `nx_timer_unit_parse_file()` through a temporary
  pathname.

Each added target has a starting corpus under `fuzz/corpus/` and was built
with `-fsanitize=fuzzer,address,undefined` in `build-fuzz/`, then smoke-run for
5 seconds.

## Manager pass

All three targets use `nx_manager_register_prepared_templates()` with
`.target` units, which the production code forces to
`NX_UNIT_KIND_GROUP`/`NX_UNIT_READY_IMMEDIATE`. Starts therefore take the real
internal/group branch of `nx_mgr_start_unit()` and never spawn a process. They
still drive the public Manager entry points:

- `nx-fuzz-manager-lifecycle`: 1-8 units; sync/async start, stop and restart,
  `start_all`, `poll`, `job_count`, `service_busy`, `job_wait_ms`,
  `service_observation`, `transitions_since`, `shutdown`. Invariants: legal
  state enums, intent convergence (RUNNING stays RUNNING, STOPPED stays
  STOPPED), `job_count <= NX_JOB_MAX`, strictly increasing transition sequence
  numbers, and all units STOPPED after shutdown.
- `nx-fuzz-manager-jobs`: nine units, one above `NX_JOB_MAX`; async start,
  stop, restart, duplicate stop/start, burst start without polling, and invalid
  operations. Invariants: bounded queue at every step, at least one rejection
  when more than `NX_JOB_MAX` stopped units request starts, drained
  `job_count == 0`, and final state convergence.
- `nx-fuzz-manager-dependencies`: 2-8 units with generated
  Requires/Wants/After/Before/Conflicts; counts 0-9, existing names, missing
  names, empty names and long names; start/stop/restart/start_all. Invariants:
  every RUNNING unit with Requires has every named dependency running; no
  RUNNING unit has a RUNNING conflict; the manager converges to STOPPED.

Campaign smoke results: lifecycle about 650 runs/10 s, jobs about 690 runs/10 s,
dependencies 3,000-15,000 runs/10 s depending on the operation mix, all without
a sanitizer report.

The jobs target found a real scheduling defect: after `stop_async()` queued a
stop job but before it ran, `start_async()` saw RUNNING and rejected the start,
so the last request was lost. Repro input
`27 a6 e1 27` (`J6bhJw==`). `src/service/manager-start.c` now detects an
in-flight stop job with `stop_job_covers()` and records `start_queued`, so the
unit restarts after the stop completes. `tests/unit/test_manager_job_order.c`
covers this order.

The dependencies target found a second real defect on the restart path:
`collect_stop()` marked every dependent and transitive dependent
`release_pending` even when the stop was the temporary stop phase of a restart
(`release=false`). The release scheduler could then stop the required base of
the restarted unit after it came back RUNNING, leaving `Requires` pointing at a
STOPPED unit. Repro seed:
`fuzz/corpus/manager-dependencies/restart-release.seed`
(`f8b4e28e25dfb4a6823159b319e0d40f47ea8dac`). `collect_stop()` now honors the
`release` flag, and `tests/unit/test_manager_job_order.c` checks restart
convergence of a three-unit Requires chain.

The two defects also have a deterministic Manager state-machine suite in
`tests/unit/test_manager_scenarios.c`, instead of relying on a single fuzz
trigger. It covers Stop -> Start (last request wins), Start -> Stop (final
STOPPED), Restart -> Restart (repeat convergence), Restart -> Stop (restart
cancelled, final STOPPED), Restart -> Shutdown (clean shutdown and no jobs),
and Shared Requires -> Restart (one owner restarts while the shared dependency
stays RUNNING for the other owner). Every scenario asserts the final state and
`job_count == 0`, not merely that the fuzz target did not crash. Full suite
after both fixes and the scenario suite: 111 passed, 1 skipped.

`nx-fuzz-runtime-load` builds a private temporary directory with 1-6 mixed
unit files and calls `nx_runtime_load()` with a temporary state directory. It
asserts `loaded` matches the return code and always calls `nx_runtime_close()`
without starting listeners or services. For a rejected load it closes, then
loads a fixed valid directory on a fresh runtime object and asserts success, so
the failed lifetime cannot poison the next one. A ten-second smoke run completed
9,177 executions without a product failure.

`tests/integration/test_runtime_load_rollback.c` independently covers manager
parse failure, activation parse failure, timer parse failure, link failure and
log-open failure. Every case checks the rejected load leaves `loaded=false`,
closes with no prepared listeners/timers/IPC, and can reuse the same runtime
object for a good lifetime. Fifty repeated failed loads keep the process FD count
unchanged. Full suite: 111 passed, 1 skipped.

`nx-fuzz-runtime-reload` uses only fixed endpoint paths inside its private
directory. The input selects one controlled transition: unchanged, add a second
listener, remove the socket unit, malformed config, unknown service, or a
three-listener reload whose last endpoint is blocked by a directory. It asserts
success/failure, listener count, old-path retention on rejection, cleanup of
partially bound new listeners, and unlink after close.

`tests/integration/test_runtime_reload.c` additionally verifies:

- a reload that adds three listeners but fails on the third retains the old
  listener, unlinks the first newly bound listener, and succeeds after the bind
  obstacle is removed;
- repeated malformed and unknown-service reloads keep the live listener and
  leave the process FD count unchanged across 50 retries;
- parse/link probe failures do not replace or unlink the old listener set.

`tests/integration/test_socket_ownership.c` starts the Socket group with
public activation APIs only:

- a SERVICE packet owns duplicated listener fds; a CONNECTION packet owns the
  accepted fd; packet close is idempotent and leaves no fd owned by the packet;
- `nx_activation_prepare()` with one good and one blocked endpoint binds
  nothing permanently: the good path is unlinked, `socket_count` returns to 0,
  and prepare succeeds after the obstacle is removed;
- reload gives the retained/replacement endpoint a new generation; stale
  backpressure control returns `NX_ERR_CONFLICT`, current generation succeeds;
- 50 prepare/connect/wait/packet-close/activation-close cycles leave the FD
  count unchanged.

`nx-fuzz-socket-activation` uses private Unix paths and only lets input choose
Accept mode, one/two endpoints, one/two clients and close ordering. It asserts
packet kind/fd count/CLOEXEC, generation-checked backpressure, idempotent close,
path cleanup and FD count. The target was swept across all 24 mode combinations
with ASan/UBSan; 112 tests pass, 1 skipped.

Two reload defects were found and fixed:

- `ListenStream=` / `ListenDatagram=` with an empty address was accepted and
  attempted to bind an empty path. `nx_socket_config_add_endpoint()` now rejects
  empty bind addresses with `NX_ERR_PARSE`; `test_socket_config.c` covers both.
- `nx_runtime_reload_sockets()` replaced the activation object without checking
  that every socket's `Service=` still existed, so an unknown service could
  silently drop the old listener set. It now parses a probe activation and
  validates links against the manager before `nx_activation_reload()` swaps
  anything.

## Next implementation order

1. Run Clang libFuzzer campaigns for `event-dispatch`, `event-timer` and
   `timer-unit`; GCC driver evidence is not a substitute.
2. `nx-fuzz-system`: extend the existing operation stream with the remaining
   issue #10 invariants and remove synthetic internal records where a public
   Manager path is available.
3. Fill the campaign columns and record Main/Deep runs only after the target
   is smoke-tested.

Manager process-exec lifecycle remains a deterministic seam: these targets
cover scheduling, jobs and dependency decisions, not fork/exec, PID files,
stdio wiring or signal delivery. A process-level target needs an injectable
executor/seam rather than real privileged spawning.
