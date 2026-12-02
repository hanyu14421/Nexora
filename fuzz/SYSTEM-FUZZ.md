# Nexora System Fuzz

nx-fuzz-system is the stage-2b system scenario target. One libFuzzer input is
decoded into a bounded operation sequence over the production Service Manager,
Socket Activation, nx-event, Timer and the FD Holder:

- `START(a)`, `STOP(a)`, `START(b)`, `STOP(b)`, poll, state query and invariant
  check;
- a real Unix-listener socket Unit is loaded through
  `nx_activation_load_dir()`, bound by `nx_activation_prepare()`, attached to a
  real `nx_event` loop, connected by a client, and delivered through
  `nx_manager_start_activation()`;
- a real `OnActiveSec=` Timer Unit is loaded through `nx_timers_load_dir()`;
  an `nx-event` defer dispatch advances an injected virtual monotonic clock,
  calls `nx_timers_poll()` and lets the Timer start reach the Manager;
- a real FD Holder listener is opened; forked clients perform a genuine store,
  non-consuming retrieve, list, getdump and delete through the holder's serve
  loop;
- an `nx-event` timer source is added, rearmed and cancelled in the same loop
  that dispatches socket and Timer work;
- an external `SIGTERM` is delivered to a supervised child, then the Manager
  poll path must reap it, mark the Unit FAILED and leave no process behind;
- a short-lived service runs under
  `unshare --user --map-root-user --mount --net --pid`; it writes its
  `/proc/self/ns/{pid,net,mnt}` inodes and the harness requires all three to
  differ from the Manager's host inodes; this probe is skipped only when the
  host forbids unprivileged user namespaces;
- two real Unit files are created in a private temporary directory and loaded
  through `nx_manager_load_dir()`;
- `b.service` has `Requires=a.service` and `After=a.service`, so start/stop
  propagation and dependency ordering use production planning;
- each Unit runs `/bin/sleep 30`; start and stop therefore exercise real
  `fork`/`exec`, signals, process groups, reaping and manager shutdown.

The harness never writes `manager.start_requests[]`, never fabricates a
`nx_start_request_token`, never constructs a pending Job and never publishes a
synthetic `NX_EVENT_STATE`. All state changes go through public Manager APIs.

The target checks:
- start success implies RUNNING and failed start does not leave RUNNING;
- stopping `a` also stops `b` through reverse `Requires` propagation;
- `b` cannot be RUNNING while required `a` is not RUNNING;
- state queries are pure;
- socket readiness reaches the activation callback, starts the service and
  re-arms the listener;
- an armed Timer becomes due only after the injected clock advances and the
  event loop dispatches it, and its start reaches the Manager;
- the FD Holder accepts a descriptor from a real client, returns a usable
  duplicate on retrieve, exports it through getdump and deletes it;
- event-timer cancellation leaves no source behind and a later add gets a
  fresh source;
- external termination is observed as a reaped FAILED Unit, not a stale
  RUNNING record;
- the namespace probe sees distinct PID, network and mount namespace inodes,
  not just a successful `unshare` exit;
- shutdown leaves all Units STOPPED, no child process, no Job, and the
  process-wide open-FD count returns to its pre-input baseline;
- the socket, FD Holder and temporary-directory paths are gone.

## Injected time and resource ledger

Timer expiry uses `nx_timer_set_clock_hook()` (a test-only seam; production
leaves it NULL), so one input can advance 150 ms of virtual monotonic time
without sleeping. The harness records open FDs before any fixture exists and
requires the same count after holder, timer, activation, event loop and Manager
have all been closed. It separately checks every loaded Unit is STOPPED, no
Unit owns a process, no Job is active and no created pathname remains.

## Process lifecycle regressions

Before extending the scenario DSL, the first audit batch is pinned as
deterministic integration tests in
`tests/integration/test_process_lifecycle_regressions.c`:

- a dependency that fails after it was briefly RUNNING rolls the dependent
  back to a non-RUNNING state with no job or process left behind;
- a missing `Requires=` fails the start plan atomically instead of leaving the
  target claimed or half-started;
- a child killed by `SIGKILL` is reaped, its signal is recorded and the Unit
  reaches `FAILED` under `Restart=no`;
- `nx_manager_shutdown()` reaps a still-running child and returns the Unit to
  `STOPPED`;
- stopping a shell service removes its child and grandchild and leaves no
  process-group member behind;
- a second Start/Stop generation gets a new PID and a later transition
  sequence; the old process cannot contaminate the new lifetime.

These tests are gates for the Timer and cross-module scenario batches. They are
not a substitute for the full 1200-second campaign or kernel cgroup proof.

This is still an in-process stage. Socket Activation, nx-event, Timer, the
FD Holder store/retrieve/list/getdump/delete path, external signal faults and
a conditional PID/NET/MNT namespace probe are integrated. Kernel cgroup
membership and process-tree-zero proof are not integrated because this
container mounts `/sys/fs/cgroup` read-only; the general cross-module handle
DSL is also still absent.
Do not describe it as full-system or exhaustive coverage.

## Build

Use the dedicated Clang build directory; do not reuse a normal build tree:

    CC=clang meson setup build-fuzz \
      --buildtype=debug \
      -Dtests=false \
      -Dfuzzers=true \
      -Db_lto=false \
      -Dnx_werror=true
    meson compile -C build-fuzz nx-fuzz-system

On AArch64 kernels with a 39-bit user virtual address space, ASan cannot
map its 4 TiB shadow. Use `-Dfuzz_sanitizers=undefined` for UBSan-only
fuzzing, or `-Dfuzz_sanitizers=none` for libFuzzer without a sanitizer.
Keep the default `address,undefined` on 48-bit kernels and CI.

## Run

    ./build-fuzz/tests/fuzz/nx-fuzz-system fuzz/corpus/system \
      -max_len=4096 -timeout=5 -rss_limit_mb=2048

Main runs a short 20-minute-per-target campaign across all registered targets;
`nx-fuzz-system` is one entry in `fuzz/targets.tsv`. The Deep workflow keeps its
separate 3-hour budget. Each campaign records its tested commit SHA and uploads
corpus/crash evidence.

## Corpus direction

The canonical seed set is produced by Main and imported one-way by Deep through
`tools/fuzz-import-corpus.sh`; Deep never writes corpus changes back to Main.
Campaign-generated inputs are uploaded as workflow artifacts, not committed
automatically. Review a candidate seed, replay it against the target, then
promote it into the matching `fuzz/corpus/<target>` directory; the next Deep
run will consume the Main bundle. Crash artifacts must be preserved and converted
into deterministic regression tests after a bug is confirmed.
