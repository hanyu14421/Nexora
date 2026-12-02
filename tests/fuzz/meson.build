# libFuzzer harnesses are verification programs, not product or dev-tool
# output. Keep them under tests/fuzz and preserve the target names used by the
# manual Fuzz workflows.
fuzz_args = ['-fsanitize=fuzzer' + fuzz_sanitize_suffix, '-fno-omit-frame-pointer']

fuzz_specs = [
  ['nx-fuzz-system', '../../fuzz/system_sequence.c', [dep_activation, dep_timer], [inc_activation, inc_service, inc_timer]],
  ['nx-fuzz-unit', '../../fuzz/unit_parser.c', dep_service, []],
  ['nx-fuzz-mountinfo', '../../fuzz/mountinfo_parser.c', dep_environment, []],
  ['nx-fuzz-lifecycle', '../../fuzz/lifecycle_sequence.c', dep_service, []],
  ['nx-fuzz-timer-transitions', '../../fuzz/timer_transitions.c', dep_timer, [inc_timer]],
  ['nx-fuzz-event-bus', '../../fuzz/event_bus.c', dep_service, []],
  ['nx-fuzz-cgroup', '../../fuzz/cgroup_parser.c', dep_environment, []],
  ['nx-fuzz-calendar', '../../fuzz/calendar_parser.c', dep_timer, []],
  ['nx-fuzz-fdholder-wire', '../../fuzz/fdholder_wire.c', dep_activation, [inc_activation]],
  ['nx-fuzz-ipc-command', '../../fuzz/ipc_command.c', dep_runtime, [inc_runtime]],
  ['nx-fuzz-socket-import', '../../fuzz/socket_import.c', dep_activation, [inc_activation]],
  ['nx-fuzz-recovery-requests', '../../fuzz/recovery_requests.c', dep_runtime, []],
  ['nx-fuzz-manager-tokens', '../../fuzz/manager_tokens.c', dep_service, [inc_service]],
  ['nx-fuzz-manager-policy', '../../fuzz/manager_policy.c', dep_service, [inc_service]],
  ['nx-fuzz-env-expand', '../../fuzz/env_expand.c', dep_service, []],
  ['nx-fuzz-unit-directory', '../../fuzz/unit_directory.c', dep_service, []],
  ['nx-fuzz-dependency-graph', '../../fuzz/dependency_graph.c', dep_service, []],
  ['nx-fuzz-socket-config', '../../fuzz/socket_config.c', dep_activation, []],
  ['nx-fuzz-timer-config', '../../fuzz/timer_config.c', dep_timer, []],
  ['nx-fuzz-manager-lifecycle', '../../fuzz/manager_lifecycle.c', dep_service, []],
  ['nx-fuzz-manager-jobs', '../../fuzz/manager_jobs.c', dep_service, []],
  ['nx-fuzz-manager-dependencies', '../../fuzz/manager_dependencies.c', dep_service, []],
  ['nx-fuzz-runtime-load', '../../fuzz/runtime_load.c', dep_runtime, [inc_runtime]],
  ['nx-fuzz-runtime-reload', '../../fuzz/runtime_reload.c', dep_runtime, [inc_runtime]],
  ['nx-fuzz-socket-activation', '../../fuzz/socket_activation.c', dep_activation, [inc_activation]],
  ['nx-fuzz-fdholder-lease', '../../fuzz/fdholder_lease.c', dep_activation, [inc_activation]],
  ['nx-fuzz-fdholder-dump', '../../fuzz/fdholder_dump.c', dep_activation, [inc_activation]],
  ['nx-fuzz-socket-reload', '../../fuzz/socket_reload.c', dep_activation, [inc_activation]],
  ['nx-fuzz-socket-unit', '../../fuzz/socket_unit.c', dep_activation, [inc_activation]],
  ['nx-fuzz-event-dispatch', '../../fuzz/event_dispatch.c', dep_activation, [inc_activation]],
  ['nx-fuzz-event-timer', '../../fuzz/event_timer.c', dep_event, []],
  ['nx-fuzz-timer-unit', '../../fuzz/timer_unit.c', [dep_timer, dep_service], []],
]

foreach spec : fuzz_specs
  executable(
    spec[0],
    spec[1],
    include_directories: spec[3],
    dependencies: spec[2],
    c_args: fuzz_args,
    link_args: fuzz_args,
    build_by_default: true,
  )
endforeach
