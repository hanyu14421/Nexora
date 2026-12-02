echo_helper_arg = '-DNX_ECHO_HELPER="' + nx_helpers_dir / 'nx_test_echo_service' + '"'
conn_helper_arg = '-DNX_CONN_HELPER="' + nx_helpers_dir / 'nx_test_conn_service' + '"'
template_helper_arg = '-DNX_TEMPLATE_HELPER="' + nx_helpers_dir / 'nx_test_template_service' + '"'
fdholder_arg = '-DNX_FDHOLDER_CLI="' + nx_tools_dir / 'nx-fdholder' + '"'
manager_arg = '-DNX_MANAGER_CLI="' + nx_tools_dir / 'nx-manager' + '"'
cli_arg = '-DNX_CLI="' + nx_bin_dir / 'nx' + '"'
runtime_arg = '-DNX_RUNTIME="' + nx_bin_dir / 'nx-runtime' + '"'
monitor_arg = '-DNX_MONITOR="' + nx_bin_dir / 'nx-monitor' + '"'
poweroff_arg = '-DNX_POWEROFF="' + nx_bin_dir / 'poweroff' + '"'
reboot_arg = '-DNX_REBOOT="' + nx_bin_dir / 'reboot' + '"'
halt_arg = '-DNX_HALT="' + nx_bin_dir / 'halt' + '"'
shutdown_arg = '-DNX_SHUTDOWN="' + nx_bin_dir / 'shutdown' + '"'

integration_specs = [
  ['test_real_environment', 'test_real_environment.c', [dep_environment], [], []],
  ['test_missing_evidence', 'test_missing_evidence.c', [dep_environment], [], []],
  ['test_core_adapter', 'test_core_adapter.c', [dep_smcore_adapter], [], []],
  ['test_exec_prefix_spawn', 'test_exec_prefix_spawn.c', [dep_service], [], []],
  ['test_exec_prefix_service', 'test_exec_prefix_service.c', [dep_service], [], []],
  ['test_shared_dependency', 'test_shared_dependency.c', [dep_service], [], []],
  ['test_service_manager', 'test_service_manager.c', [dep_service], [], []],
  ['test_conflicts', 'test_conflicts.c', [dep_service], [], []],
  ['test_stop_propagation', 'test_stop_propagation.c', [dep_service], [], []],
  ['test_instance_leases', 'test_instance_leases.c', [dep_service], [], []],
  ['test_lifecycle_target', 'test_lifecycle_target.c', [dep_service], [], []],
  ['test_lifecycle_kinds', 'test_lifecycle_kinds.c', [dep_service], [], []],
  ['test_job_queue', 'test_job_queue.c', [dep_service], [], []],
  ['test_exec_stop', 'test_exec_stop.c', [dep_service], [], []],
  ['test_exec_stop_cleanup', 'test_exec_stop_cleanup.c', [dep_service], [], []],
  ['test_restart_stress', 'test_restart_stress.c', [dep_service], [], []],
  ['test_process_identity', 'test_process_identity.c', [dep_service], [], []],
  ['test_process_lifecycle_regressions', 'test_process_lifecycle_regressions.c', [dep_service], [], []],
  ['test_restart_dependencies', 'test_restart_dependencies.c', [dep_service], [], []],
  ['test_socket_activation', 'test_socket_activation.c', [dep_activation], [], [echo_helper_arg]],
  ['test_socket_template', 'test_socket_template.c', [dep_activation], [], [template_helper_arg]],
  ['test_connection_template', 'test_connection_template.c', [dep_service], [], [template_helper_arg]],
  ['test_handler_dependency', 'test_handler_dependency.c', [dep_service], [], [template_helper_arg]],
  ['test_fdholder', 'test_fdholder.c', [dep_activation], [], [fdholder_arg]],
  ['test_fdholder_dump', 'test_fdholder_dump.c', [dep_activation], [], []],
  ['test_fdholder_access', 'test_fdholder_access.c', [dep_activation], [], [fdholder_arg]],
  ['test_fdholder_ack', 'test_fdholder_ack.c', [dep_activation], [], []],
  ['test_fdholder_ack_loss', 'test_fdholder_ack_loss.c', [dep_activation], [inc_activation], []],
  ['test_socket_faults', 'test_socket_faults.c', [dep_activation], [], []],
  ['test_socket_accept', 'test_socket_accept.c', [dep_activation], [], [echo_helper_arg, conn_helper_arg]],
  ['test_socket_accept_source', 'test_socket_accept_source.c', [dep_activation], [], []],
  ['test_event_socket_reentry', 'test_event_socket_reentry.c', [dep_activation], [], []],
  ['test_service_reload', 'test_service_reload.c', [dep_service], [inc_service], [manager_arg]],
  ['test_timer_runtime', 'test_timer_runtime.c', [dep_timer], [], []],
  ['test_timer_runtime_extra', 'test_timer_runtime_extra.c', [dep_timer], [], []],
  ['test_event_timer_reentry', 'test_event_timer_reentry.c', [dep_event], [], []],
  ['test_timer_reload_guard', 'test_timer_reload_guard.c', [dep_timer, dep_service], [], []],
  ['test_timer_manager_remove', 'test_timer_manager_remove.c', [dep_timer, dep_service], [], []],
  ['test_timer_persist_recovery', 'test_timer_persist_recovery.c', [dep_timer], [], []],
  ['test_runtime', 'test_runtime.c', [dep_runtime], [], []],
  ['test_runtime_recovery', 'test_runtime_recovery.c', [dep_runtime], [], []],
  ['test_runtime_activation_async', 'test_runtime_activation_async.c', [dep_runtime], [], []],
  ['test_socket_connection_object', 'test_socket_connection_object.c', [dep_runtime], [], []],
  ['test_manager_activation_api', 'test_manager_activation_api.c', [dep_service], [], []],
  ['test_ipc_credentials', 'test_ipc_credentials.c', [dep_runtime], [], []],
  ['test_runtime_faults', 'test_runtime_faults.c', [dep_runtime], [], []],
  ['test_runtime_load_rollback', 'test_runtime_load_rollback.c', [dep_runtime], [], []],
  ['test_runtime_reload', 'test_runtime_reload.c', [dep_runtime], [], []],
  ['test_socket_ownership', 'test_socket_ownership.c', [dep_activation], [], []],

  ['test_phase_e5', 'test_phase_e5.c', [dep_runtime], [], []],
  ['test_socket_exec', 'test_socket_exec.c', [dep_runtime], [], []],
  ['test_cleanup_retry', 'test_cleanup_retry.c', [dep_runtime], [], []],
  ['test_ipc_protocol', 'test_ipc_protocol.c', [dep_runtime], [], []],
  ['test_service_output', 'test_service_output.c', [dep_runtime, dep_log], [], []],
  ['test_nx_cli', 'test_nx_cli.c', [dep_check], [], [cli_arg, poweroff_arg, reboot_arg, halt_arg, shutdown_arg]],
  ['test_nx_ctl', 'test_nx_ctl.c', [dep_check], [], [cli_arg, runtime_arg, monitor_arg, poweroff_arg]],
]

foreach spec : integration_specs
  integration_exe = executable(
    spec[0],
    spec[1],
    include_directories: [inc_tests] + spec[3],
    dependencies: spec[2],
    c_args: ['-U_FORTIFY_SOURCE'] + spec[4],
  )
  test(
    spec[0],
    integration_exe,
    env: test_env,
    workdir: nx_test_workdir,
    suite: 'integration',
  )
endforeach
