# Nexora Stateful Fuzz (NSF)

NSF is an opt-in verification layer for parser boundaries and deterministic
lifecycle/event sequences. It is separate from release binaries and never runs
as PID 1 or performs host-level lifecycle operations.

## Fuzz targets

- nx-fuzz-unit: arbitrary bytes through the production Unit file parser. The
  public API accepts a pathname, so the harness uses a private mkstemp file.
  Inputs are capped at 32 KiB.
- nx-fuzz-mountinfo: arbitrary NUL-terminated text through the production
  mountinfo parser. Inputs are capped at 64 KiB.
- nx-fuzz-lifecycle: byte-coded operations against the production lifecycle
  record and event ring. It checks rejected-transition immutability, lifecycle
  timestamps, target state and monotonically increasing consumed event IDs.
- nx-fuzz-timer-transitions: generates legal Manager lifecycle transition batches
  and submits each batch to the production Timer transition consumer as one
  poll. It checks active/inactive trigger arming, transition timestamps and
  due-time calculations, including RUNNING followed by exit between polls.
- nx-fuzz-event-bus: model-checks the production bounded event ring under
  publish/pop/peek/find sequences, including wraparound, full-queue eviction,
  monotonically assigned sequence numbers and dropped-event accounting.
- nx-fuzz-cgroup: sends arbitrary text through the production self-cgroup and
  cgroup-mount parsers, checking all public collection bounds.
- nx-fuzz-calendar: fuzzes the production OnCalendar parser and deterministic
  next-occurrence calculation without reading or changing the host clock.
- nx-fuzz-fdholder-wire: feeds malformed/truncated s6-style frames through the
  production frame receiver over a bounded socketpair, and exercises deadline
  decoding. No external socket or descriptor is imported.
- nx-fuzz-fdholder-lease: drives the production retrieve/ACK/expire handlers
  over real socketpairs with an injected monotonic clock. Input selects entry
  ids, lease/duplicate-retrieve/ACK operations, wrong tokens and TTL advances;
  it asserts token identity, rollback visibility, entry-TTL precedence,
  close/drain cleanup and FD-count stability without writing lease fields.
- nx-fuzz-fdholder-dump: drives the production client Dump transaction
  (`nx_fdh_getdump_io()`) against a scripted holder over real socketpairs.
  Input selects output capacity and a reply/stream mode: legal empty and
  single-record Dumps, `total>0/chunk=0`, `chunk>total`, missing final chunk,
  short buffer, error reply, truncated header, close between header and data,
  malformed record, a valid record followed by a malformed record that
  carries its own FD, and oversized frame length. Each failure is followed by
  a fresh legal Dump on a new socketpair; FD count and FD validity are checked.
- nx-fuzz-socket-reload: transactional `nx_activation_reload()` over a private
  temporary directory. Input selects no-change, add/remove listener, delivery
  policy change, duplicate address, bind failure, empty ListenStream, invalid
  Accept, remove-first, remove-and-rebuild, endpoint reorder, reload while an
  activation request holds duplicated listeners, failed-then-successful retry,
  and three add/remove cycles. Addresses are fixed Unix paths under mkdtemp.
  Successful reloads retain reused fd/generation and create/remove the expected
  path; removed endpoints must close their fd and unlink the path; a rebuilt
  endpoint must get a new generation; failures keep the old listener accepting;
  in-flight request descriptors survive reload; close removes paths and returns
  the fd count to baseline.
- nx-fuzz-socket-unit: mode 0 feeds arbitrary bytes to the production
  `nx_socket_unit_parse_file()` without binding; fixed modes cover a valid
  minimal unit, empty/duplicate/too-many listeners, invalid MaxConnections and
  Accept, unknown directive, and a parse-success/prepare-failure path whose
  parent is a regular file. Successful prepare must create exactly one
  listener, accept a client and remove its path on close; failed parse or
  prepare must leave no listener or path.
- nx-fuzz-event-dispatch: drives nx-event source lifetime and dispatch
  reentry. Modes free the dispatching source, free another ready source from
  the callback, add a new IO source during dispatch, close and reuse the same
  numeric fd in the callback, and consume two readiness rounds from one source.
  Mode 5 attaches a real Unix listener to nx-event, closes and rebinds the same
  path inside the callback, reattaches, then connects again; the second
  dispatch may reach only the new source. Every mode is built through
  `nx_event_add_io`/`nx_activation_attach_event`, never by editing source slots.
- nx-fuzz-event-timer: drives the real event-loop timer path. Fixed 1–2 ms
  timers cover one-shot disarming, periodic kernel-expiration coalescing,
  re-arm/free/recreate of a timer already in the ready batch, an IO callback
  deleting a ready timer, quit with remaining ready timers and a defer, and
  timerfd count returning to baseline. No timerfd or source slot is written
  directly.
- nx-fuzz-timer-unit: drives fixed Timer unit fixtures through the public
  parser, collection, `nx_timers_start()` and `nx_timers_poll_async()` path
  with a real Manager. Covers OnBootSec, OnActiveSec, OnUnitActiveSec, an
  OnCalendar occurrence that is not due, two timers due one per poll, and
  stop/restart. It does not edit Timer runtime or Manager request records.
- nx-fuzz-ipc-command: exercises the production NXIPC command dispatcher with
  an in-memory manager and fail-closed shutdown/recovery callbacks. It never
  opens an IPC listener or executes lifecycle actions.
- nx-fuzz-socket-import: imports loopback-only test sockets through the
  production ownership path, checks CLOEXEC/nonblocking invariants, injects
  flag-setup failures, and verifies close/idempotence behavior.
- nx-fuzz-recovery-requests: explores the production recovery-request gate
  under combinations of shutdown, stopping, duplicate-request and
  already-attempted states. It does not execute recovery transactions.
- nx-fuzz-manager-policy: model-checks production restart-policy decisions and
  start-limit budget/window accounting over generated exit and clock samples.
- nx-fuzz-manager-tokens: drives the bounded Manager Timer-producer/token
  registry without spawning services. It covers batch-close atomicity,
  generation invalidation, pending/terminal delivery, ACK/retire gap behavior
  and final shutdown sealing.
- nx-fuzz-env-expand: exercises `nx_env_expand()` with bounded input/output,
  valid and empty entry tables, and the invalid `NULL` table plus non-zero
  entry count combination, which must return `NX_ERR_INVALID_ARGUMENT`.
- nx-fuzz-unit-directory: writes up to four `.service` files into a private
  temporary directory and drives `nx_unit_load_dir()` with a capacity of four.
- nx-fuzz-dependency-graph: constructs public `nx_unit` arrays and calls both
  dependency-plan entry points. Counts 0, 1, 7, 8 and 9 are generated; count 9
  is only stored in the count field so an overflow must be rejected before
  the dependency array is read.
- nx-fuzz-socket-config: parses arbitrary Socket configuration through a
  private temporary pathname.
- nx-fuzz-timer-config: parses arbitrary Timer configuration through a private
  temporary pathname.

The lifecycle target is deterministic model-level stateful fuzzing. The new
manager target covers pure restart policy and start-limit accounting, not
process-spawning manager jobs. Recovery currently covers request admission,
not the stop/start transaction. Socket import uses local ephemeral sockets,
not a real service handoff. These are deliberate safety boundaries.

True Manager operation-sequence fuzzing, Recovery transaction rollback,
Socket accept/handoff interleavings and scheduler concurrency still require
dedicated injectable process, clock and scheduler seams. Random sleeps are
not an acceptable substitute.

## Build

Use a dedicated Clang build directory. Fuzzing instruments project libraries
with coverage, ASan and UBSan; do not reuse a normal build tree.

    CC=clang meson setup build-fuzz \
      --buildtype=debug \
      -Dtests=false \
      -Dfuzzers=true \
      -Db_lto=false \
      -Dnx_werror=true
    meson compile -C build-fuzz

On AArch64 kernels with a 39-bit user virtual address space, ASan cannot
map its 4 TiB shadow. Use `-Dfuzz_sanitizers=undefined` for UBSan-only
fuzzing, or `-Dfuzz_sanitizers=none` for libFuzzer without a sanitizer.
Keep the default `address,undefined` on 48-bit kernels and CI.

## Run

    ./build-fuzz/tests/fuzz/nx-fuzz-unit fuzz/corpus/unit -max_len=32768 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-mountinfo fuzz/corpus/mountinfo -max_len=65536 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-lifecycle fuzz/corpus/lifecycle -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-timer-transitions fuzz/corpus/timer-transitions -max_len=512 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-event-bus fuzz/corpus/event-bus -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-cgroup fuzz/corpus/cgroup -max_len=65536 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-calendar fuzz/corpus/calendar -max_len=191 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-fdholder-wire fuzz/corpus/fdholder-wire -max_len=4102 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-ipc-command fuzz/corpus/ipc -max_len=511 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-socket-import fuzz/corpus/socket-import -max_len=128 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-recovery-requests fuzz/corpus/recovery -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-manager-policy fuzz/corpus/manager-policy -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-manager-tokens fuzz/corpus/manager-tokens -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-env-expand fuzz/corpus/env-expand -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-unit-directory fuzz/corpus/unit-directory -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-dependency-graph fuzz/corpus/dependency-graph -max_len=4096 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-socket-config fuzz/corpus/socket-config -max_len=8192 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-timer-config fuzz/corpus/timer-config -max_len=8192 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-manager-lifecycle fuzz/corpus/manager-lifecycle -max_len=256 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-manager-jobs fuzz/corpus/manager-jobs -max_len=128 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-manager-dependencies fuzz/corpus/manager-dependencies -max_len=512 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-runtime-load fuzz/corpus/runtime-load -max_len=1024 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-runtime-reload fuzz/corpus/runtime-reload -max_len=64 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-socket-activation fuzz/corpus/socket-activation -max_len=32 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-fdholder-lease fuzz/corpus/fdholder-lease -max_len=128 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-fdholder-dump fuzz/corpus/fdholder-dump -max_len=16 -timeout=5
    ./build-fuzz/tests/fuzz/nx-fuzz-socket-reload fuzz/corpus/socket-reload -max_len=4 -timeout=10
    ./build-fuzz/tests/fuzz/nx-fuzz-socket-unit fuzz/corpus/socket-unit -max_len=2048 -timeout=10
    ./build-fuzz/tests/fuzz/nx-fuzz-event-dispatch fuzz/corpus/event-dispatch -max_len=8 -timeout=10
    ./build-fuzz/tests/fuzz/nx-fuzz-event-timer fuzz/corpus/event-timer -max_len=4 -timeout=10
    ./build-fuzz/tests/fuzz/nx-fuzz-timer-unit fuzz/corpus/timer-unit -max_len=4 -timeout=20

The `manager-tokens` corpus carries the S1-S15 contract seeds: empty/duplicate
close, invalid generation, terminal-unacked close, ACK on pending/terminal,
gap pressure, generation reuse, job terminal success/failure, missing service,
multi-producer and final shutdown. Each seed is a byte-coded operation log and
can be replayed individually.

For a short smoke run, add -max_total_time=30. Longer campaigns should have
explicit time and resource limits.

## Reproduction and corpus handling

libFuzzer prints the reproducing input or writes a crash artifact such as
crash-<hash>. Preserve the artifact, command line, compiler version and tested
commit SHA. Add confirmed regression inputs to the matching corpus directory
and add deterministic regression tests when possible. Never silently discard
crash artifacts.

## Safety boundary

These targets only parse temporary input or mutate in-memory test objects.
They must never invoke nx-init, reboot, poweroff, host mount operations,
host cgroup migration or arbitrary service commands. Future integration
targets must use explicit test seams and isolated process namespaces.

## Main/Deep campaign loop

Main runs a short regression campaign over every registered target: about
20 minutes per target. The target/corpus registry is `fuzz/targets.tsv`; the
local entry point is:

    ./tools/fuzz-main.sh --configure --target nx-fuzz-event-timer --seconds 1200
    ./tools/fuzz-main.sh --configure --target all --seconds 1200

The GitHub workflow `.github/workflows/fuzz-main.yml` compiles all targets once
in a unified `build` job, uploads `nexora-fuzz-binaries`, then fans out: each
matrix job downloads the backend, imports the latest successful Main corpus
bundle when one exists, and runs only its own binary for 20 minutes. This keeps
one build definition while still isolating target execution.
Campaign output is never committed back to Main or Deep.

Deep's `fuzz-ci.yml` imports the latest successful `nexora-main-fuzz-corpus`
bundle one-way at campaign start:

    ./tools/fuzz-import-corpus.sh --run-id <fuzz-main-run-id> --repo hanyu14421/Nexora

The import deduplicates seeds into the deep working tree; it never uploads,
commits, or writes back to Main. Main is the only corpus producer, Deep only
consumes it. A confirmed crash is preserved as an artifact and converted into a
deterministic regression before promotion.
