# Nexora Stateful Fuzz (NSF)

NSF is an opt-in verification layer for parser boundaries and deterministic
lifecycle/event sequences. It is separate from release binaries and never runs
as PID 1 or performs host-level lifecycle operations.

## Initial targets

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

The lifecycle target is deterministic model-level stateful fuzzing. It is not
yet concurrent Service Manager/Timer/Socket fuzzing. Those require explicit
scheduler/test seams; random sleeps are not an acceptable substitute.

## Build

Use a dedicated Clang build directory. Fuzzing instruments project libraries
with coverage, ASan and UBSan; do not reuse a normal build tree.

    CC=clang cmake -S . -B build-fuzz -G Ninja \
      -DCMAKE_BUILD_TYPE=Debug \
      -DNEXORA_BUILD_TESTS=OFF \
      -DNEXORA_BUILD_FUZZERS=ON \
      -DNEXORA_LTO=OFF \
      -DNEXORA_WERROR=ON
    cmake --build build-fuzz --target nx-fuzz-unit nx-fuzz-mountinfo nx-fuzz-lifecycle nx-fuzz-timer-transitions nx-fuzz-event-bus nx-fuzz-cgroup nx-fuzz-calendar

## Run

    ./build-fuzz/nx-fuzz-unit fuzz/corpus/unit -max_len=32768 -timeout=5
    ./build-fuzz/nx-fuzz-mountinfo fuzz/corpus/mountinfo -max_len=65536 -timeout=5
    ./build-fuzz/nx-fuzz-lifecycle fuzz/corpus/lifecycle -max_len=4096 -timeout=5
    ./build-fuzz/nx-fuzz-timer-transitions fuzz/corpus/timer-transitions -max_len=512 -timeout=5
    ./build-fuzz/nx-fuzz-event-bus fuzz/corpus/event-bus -max_len=4096 -timeout=5
    ./build-fuzz/nx-fuzz-cgroup fuzz/corpus/cgroup -max_len=65536 -timeout=5
    ./build-fuzz/nx-fuzz-calendar fuzz/corpus/calendar -max_len=191 -timeout=5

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
