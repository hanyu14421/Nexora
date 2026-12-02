# Nexora System Fuzz

nx-fuzz-system is the stage-2a system scenario target. One libFuzzer input is
decoded into a bounded operation sequence over the production Service Manager
and Socket Activation:

- `START(a)`, `STOP(a)`, `START(b)`, `STOP(b)`, poll, state query and invariant
  check;
- a real Unix-listener socket Unit is loaded through
  `nx_activation_load_dir()`, bound by `nx_activation_prepare()`, attached to a
  real `nx_event` loop, connected by a client, and delivered through
  `nx_manager_start_activation()`;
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
- shutdown leaves all Units STOPPED, removes the socket path and no child
  process behind.

This is still an in-process stage. FD Holder, Timer, namespaces and concurrent
scheduling are not yet integrated. Socket Activation reaches nx-event and the
Manager; Timer is the next Stage 2 batch. Do not describe it as full-system or
exhaustive coverage.

## Build

Use the dedicated Clang build directory; do not reuse a normal build tree:

    CC=clang meson setup build-fuzz \
      --buildtype=debug \
      -Dtests=false \
      -Dfuzzers=true \
      -Db_lto=false \
      -Dnx_werror=true
    meson compile -C build-fuzz nx-fuzz-system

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
