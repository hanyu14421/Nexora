# The system target composes production modules in one deterministic
# operation-sequence harness. Keep it as one executable so libFuzzer explores
# cross-module sequences in a shared input space.
fuzz_args = ['-fsanitize=fuzzer,address,undefined', '-fno-omit-frame-pointer']

executable(
  'nx-fuzz-system',
  '../../fuzz/system_sequence.c',
  include_directories: [inc_activation, inc_service, inc_timer],
  dependencies: [dep_activation, dep_timer],
  c_args: fuzz_args,
  link_args: fuzz_args,
  build_by_default: true,
)
