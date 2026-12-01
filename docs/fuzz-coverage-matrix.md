# Fuzz 2.0 Coverage Matrix

Baseline audited for issue #10.

- `main` at `b338c86`: one integrated target, `nx-fuzz-system`, with canonical
  corpus `fuzz/corpus/system` and a 20-minute manual campaign.
- `chatgpt-deep-ci` at `4285f6a`: the same integrated target plus the 13 legacy
  focused targets under `fuzz/`, all registered by `tests/fuzz/meson.build`.
  The Deep campaign runs `nx-fuzz-system` for 3 hours and imports the main
  corpus one way.
- There is no separate “Fuzz 2.0” branch. Main owns the canonical system corpus;
  Deep owns the longer campaign and the legacy focused harnesses.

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
| `nx-fuzz-system` | Socket activation, nx-event, Manager token ledger, lifecycle, event bus and Timer transitions | Bounded structured operation sequence | smoke-tested; campaign path exists on both branches |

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
| `nx-fuzz-manager-lifecycle` | `nx-fuzz-lifecycle` partial | Needs public Manager Start/Stop/Restart path | planned |
| `nx-fuzz-manager-jobs` | `nx-fuzz-manager-tokens` partial | Needs Job enqueue/cancel/fail/timeout path | planned |
| `nx-fuzz-manager-dependencies` | none | Needs Manager registration plus graph/plan integration | planned |
| `nx-fuzz-runtime-load` | none | Needs runtime load/state convergence target | planned |
| `nx-fuzz-runtime-reload` | none | Needs runtime reload/rollback target | planned |
| `nx-fuzz-socket-unit` | `nx-fuzz-socket-import` partial | Needs Socket Unit parse plus bind/ownership path | planned |
| `nx-fuzz-socket-reload` | none | Needs live listener reload and old-resource cleanup | planned |
| `nx-fuzz-socket-activation` | none | Needs listener event to activation request path | planned |
| `nx-fuzz-fdholder-wire` | `nx-fuzz-fdholder-wire` | Reuse | smoke-tested |
| `nx-fuzz-fdholder-dump` | none | Needs bounded SetDump/GetDump state machine | planned |
| `nx-fuzz-fdholder-lease` | none | Needs Lease/ACK/TTL/disconnect state machine | planned |
| `nx-fuzz-event-source` | `nx-fuzz-event-bus` partial | Needs event-loop source lifecycle | planned |
| `nx-fuzz-event-dispatch` | `nx-fuzz-event-bus` partial | Needs dispatch order and ready-item isolation | planned |
| `nx-fuzz-event-timer` | `nx-fuzz-timer-transitions` partial | Needs event-loop timer re-arm semantics | planned |
| `nx-fuzz-timer-unit` | `nx-fuzz-timer-transitions` partial | Needs Manager observation to Timer consumption | planned |
| `nx-fuzz-system` | `nx-fuzz-system` | Present on main and Deep; audit whether the synthetic token record is an acceptable production seam | implemented / smoke-tested |

Current Deep target set: 13 legacy + `nx-fuzz-system` + 5 added = 19 binaries.
Main builds only `nx-fuzz-system`. Remaining dedicated targets: 14.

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

## Next implementation order

1. `nx-fuzz-manager-lifecycle`, `nx-fuzz-manager-jobs`,
   `nx-fuzz-manager-dependencies`: use public Manager APIs and deterministic
   process/job test seams; do not write internal job arrays.
2. `nx-fuzz-runtime-load`, `nx-fuzz-runtime-reload`: drive the runtime state
   and verify path/generation/resource convergence.
3. `nx-fuzz-socket-unit`, `nx-fuzz-socket-reload`, `nx-fuzz-socket-activation`:
   bind loopback-only listeners, use a virtual clock, and assert one-owner FD
   handoff and cleanup.
4. `nx-fuzz-fdholder-dump`, `nx-fuzz-fdholder-lease`: bounded multi-frame
   protocol state machines with a single cleanup exit.
5. `nx-fuzz-event-source`, `nx-fuzz-event-dispatch`, `nx-fuzz-event-timer`,
   `nx-fuzz-timer-unit`: exercise the real event loop and Manager observation
   path rather than constructing transition records directly.
6. `nx-fuzz-system`: extend the existing operation stream with the remaining
   issue #10 invariants and remove synthetic internal records where a public
   Manager path is available.
7. Fill the campaign columns and record Main/Deep runs only after the target
   is smoke-tested.
