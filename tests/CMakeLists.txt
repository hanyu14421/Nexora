set(NX_TEST_FIXTURES "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

function(nx_add_test name source lib)
  add_executable(${name} ${source})
  target_link_libraries(${name} PRIVATE ${lib})
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    # Same strict set as the libraries, so a test cannot hide a warning the
    # product build would fail on.
    set(NX_TEST_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes
        -Wmissing-prototypes -Wvla -Wpointer-arith -Wformat=2)
    if(NEXORA_WERROR)
      list(APPEND NX_TEST_WARNINGS -Werror)
    endif()
    target_compile_options(${name} PRIVATE ${NX_TEST_WARNINGS})
    if(CMAKE_C_FLAGS MATCHES "-fanalyzer")
      # Test fixtures deliberately exercise failed socket/pipe setup. GCC's
      # fd analyzer follows those failure paths and reports phantom leaks or
      # phase errors. Keep all other analyzer diagnostics for tests; product
      # targets keep the full fd analysis. Probe each warning because the fd
      # warnings arrived in different GCC releases.
      set(NX_TEST_ANALYZER_FD_FLAGS)
      if(NEXORA_CC_HAS_ANALYZER_FD_LEAK)
        list(APPEND NX_TEST_ANALYZER_FD_FLAGS -Wno-analyzer-fd-leak)
      endif()
      if(NEXORA_CC_HAS_ANALYZER_FD_PHASE)
        list(APPEND NX_TEST_ANALYZER_FD_FLAGS -Wno-analyzer-fd-phase-mismatch)
      endif()
      if(NEXORA_CC_HAS_ANALYZER_FD_USE)
        list(APPEND NX_TEST_ANALYZER_FD_FLAGS -Wno-analyzer-fd-use-without-check)
      endif()
      if(NX_TEST_ANALYZER_FD_FLAGS)
        target_compile_options(${name} PRIVATE ${NX_TEST_ANALYZER_FD_FLAGS})
      endif()
    endif()
  endif()
  get_filename_component(nx_test_group ${source} DIRECTORY)
  set(nx_test_timeout "")
  if(nx_test_group STREQUAL "unit")
    set(nx_test_label unit)
  elseif(nx_test_group STREQUAL "scenario")
    set(nx_test_label scenario)
    set(nx_test_timeout 60)
  else()
    set(nx_test_label integration)
  endif()
  nx_set_runtime_dir(${name} "${CMAKE_BINARY_DIR}/tests/${nx_test_group}")
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "NX_FIXTURES=${NX_TEST_FIXTURES};NX_CTEST=1"
                         SKIP_RETURN_CODE 77 LABELS ${nx_test_label})
  if(nx_test_timeout)
    set_tests_properties(${name} PROPERTIES TIMEOUT ${nx_test_timeout})
  endif()
endfunction()

set(NX_ENV_TESTS
    test_io
    test_evidence
    test_mountinfo
    test_cgroup
    test_distro
    test_container
    test_host_type
    test_namespace
    test_pid1_identity
    test_pid1_bootstrap
    test_pid1_control
    test_capabilities
    test_detect)

foreach(unit ${NX_ENV_TESTS})
  nx_add_test(${unit} unit/${unit}.c nexora_environment)
endforeach()

# Core tests link only the core facade: they prove the interface works without
# any detection implementation behind it.
nx_add_test(test_nx_event unit/test_nx_event.c nexora_event)
nx_add_test(test_core_environment unit/test_core_environment.c nexora_smcore)
nx_add_test(test_core_policy unit/test_core_policy.c nexora_smcore)
nx_add_test(test_manager_pid_ownership unit/test_manager_pid_ownership.c nexora_service)
nx_add_test(test_manager_tokens unit/test_manager_tokens.c nexora_service)
nx_add_test(test_manager_tokens_generation unit/test_manager_tokens_generation.c nexora_service)

nx_add_test(test_real_environment integration/test_real_environment.c nexora_environment)
nx_add_test(test_missing_evidence integration/test_missing_evidence.c nexora_environment)
nx_add_test(test_core_adapter integration/test_core_adapter.c nexora_smcore_adapter)

# Service manager: pure units first, then real child processes.
nx_add_test(test_activation_plan unit/test_activation_plan.c nexora_common)
nx_add_test(test_process unit/test_process.c nexora_service)
nx_add_test(test_exec_prefix unit/test_exec_prefix.c nexora_service)
nx_add_test(test_process_cleanup unit/test_process_cleanup.c nexora_service)
nx_add_test(test_run_in_cgroup unit/test_run_in_cgroup.c nexora_service)
nx_add_test(test_service_state unit/test_service_state.c nexora_service)
nx_add_test(test_unit_config unit/test_unit_config.c nexora_service)
nx_add_test(test_unit_syntax_edges unit/test_unit_syntax_edges.c nexora_service)
target_link_libraries(test_unit_syntax_edges PRIVATE nexora_activation nexora_timer nexora_check)
nx_add_test(test_exec_context unit/test_exec_context.c nexora_service)
nx_add_test(test_exec_prefix_spawn integration/test_exec_prefix_spawn.c nexora_service)
nx_add_test(test_exec_prefix_service integration/test_exec_prefix_service.c nexora_service)
nx_add_test(test_dependency unit/test_dependency.c nexora_service)
nx_add_test(test_graph unit/test_graph.c nexora_service)
nx_add_test(test_event unit/test_event.c nexora_service)
nx_add_test(test_shared_dependency integration/test_shared_dependency.c nexora_service)
nx_add_test(test_service_manager integration/test_service_manager.c nexora_service)
nx_add_test(test_conflicts integration/test_conflicts.c nexora_service)
nx_add_test(test_stop_propagation integration/test_stop_propagation.c nexora_service)
nx_add_test(test_instance_leases integration/test_instance_leases.c nexora_service)
nx_add_test(test_lifecycle_target integration/test_lifecycle_target.c nexora_service)
nx_add_test(test_lifecycle_kinds integration/test_lifecycle_kinds.c nexora_service)
nx_add_test(test_job_queue integration/test_job_queue.c nexora_service)
nx_add_test(test_exec_stop integration/test_exec_stop.c nexora_service)
nx_add_test(test_exec_stop_cleanup integration/test_exec_stop_cleanup.c nexora_service)
nx_add_test(test_restart_stress integration/test_restart_stress.c nexora_service)
nx_add_test(test_process_identity integration/test_process_identity.c nexora_service)
nx_add_test(test_restart_dependencies integration/test_restart_dependencies.c nexora_service)

# Socket activation: parser unit test + real TCP/UDP/Unix handoff test.
add_executable(nx_test_echo_service helpers/echo_service.c)
nx_set_runtime_dir(nx_test_echo_service "${CMAKE_BINARY_DIR}/tests/helpers")
add_executable(nx_test_conn_service helpers/conn_service.c)
nx_set_runtime_dir(nx_test_conn_service "${CMAKE_BINARY_DIR}/tests/helpers")
add_executable(nx_test_template_service helpers/template_conn_service.c)
nx_set_runtime_dir(nx_test_template_service "${CMAKE_BINARY_DIR}/tests/helpers")
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  set(NX_HELPER_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes
      -Wmissing-prototypes -Wvla -Wpointer-arith -Wformat=2)
  if(NEXORA_WERROR)
    list(APPEND NX_HELPER_WARNINGS -Werror)
  endif()
  target_compile_options(nx_test_echo_service PRIVATE ${NX_HELPER_WARNINGS})
  target_compile_options(nx_test_conn_service PRIVATE ${NX_HELPER_WARNINGS})
  target_compile_options(nx_test_template_service PRIVATE ${NX_HELPER_WARNINGS})
endif()

nx_add_test(test_socket_config unit/test_socket_config.c nexora_activation)
nx_add_test(test_socket_lifecycle unit/test_socket_lifecycle.c nexora_activation)
target_include_directories(test_socket_lifecycle PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/activation)
nx_add_test(test_socket_endpoint unit/test_socket_endpoint.c nexora_activation)
nx_add_test(test_socket_activation integration/test_socket_activation.c nexora_activation)
target_compile_definitions(test_socket_activation PRIVATE
                           NX_ECHO_HELPER="$<TARGET_FILE:nx_test_echo_service>")
add_dependencies(test_socket_activation nx_test_echo_service)

nx_add_test(test_socket_template integration/test_socket_template.c nexora_activation)
target_compile_definitions(test_socket_template PRIVATE
                           NX_TEMPLATE_HELPER="$<TARGET_FILE:nx_test_template_service>")
add_dependencies(test_socket_template nx_test_template_service)

nx_add_test(test_connection_template integration/test_connection_template.c nexora_service)
nx_add_test(test_handler_dependency integration/test_handler_dependency.c nexora_service)
target_compile_definitions(test_handler_dependency PRIVATE
                           NX_TEMPLATE_HELPER="$<TARGET_FILE:nx_test_template_service>")
add_dependencies(test_handler_dependency nx_test_template_service)
target_compile_definitions(test_connection_template PRIVATE
                           NX_TEMPLATE_HELPER="$<TARGET_FILE:nx_test_template_service>")
add_dependencies(test_connection_template nx_test_template_service)

nx_add_test(test_fdholder integration/test_fdholder.c nexora_activation)
target_compile_definitions(test_fdholder PRIVATE
                           NX_FDHOLDER_CLI="$<TARGET_FILE:nx-fdholder>")
add_dependencies(test_fdholder nx-fdholder)
nx_add_test(test_fdholder_dump integration/test_fdholder_dump.c nexora_activation)
nx_add_test(test_fdholder_access integration/test_fdholder_access.c nexora_activation)
nx_add_test(test_fdholder_ack integration/test_fdholder_ack.c nexora_activation)
nx_add_test(test_fdholder_ack_loss integration/test_fdholder_ack_loss.c nexora_activation)
target_include_directories(test_fdholder_ack_loss PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/activation)
nx_add_test(test_fdholder_lease unit/test_fdholder_lease.c nexora_activation)
target_include_directories(test_fdholder_lease PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/activation)
nx_add_test(test_fdholder_wire unit/test_fdholder_wire.c nexora_activation)
target_include_directories(test_fdholder_wire PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/activation)
nx_add_test(test_fdholder_atomic unit/test_fdholder_atomic.c nexora_activation)
target_include_directories(test_fdholder_atomic PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/activation)
nx_add_test(test_fdholder_setdump_multiframe unit/test_fdholder_setdump_multiframe.c
            nexora_activation)
target_include_directories(test_fdholder_setdump_multiframe PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/activation)
target_compile_definitions(test_fdholder_access PRIVATE
                           NX_FDHOLDER_CLI="$<TARGET_FILE:nx-fdholder>")
add_dependencies(test_fdholder_access nx-fdholder)
nx_add_test(test_socket_faults integration/test_socket_faults.c nexora_activation)
nx_add_test(test_path_ownership unit/test_path_ownership.c nexora_activation)
nx_add_test(test_socket_options unit/test_socket_options.c nexora_activation)
nx_add_test(test_socket_accept integration/test_socket_accept.c nexora_activation)
target_compile_definitions(test_socket_accept PRIVATE
                           NX_ECHO_HELPER="$<TARGET_FILE:nx_test_echo_service>"
                           NX_CONN_HELPER="$<TARGET_FILE:nx_test_conn_service>")
add_dependencies(test_socket_accept nx_test_echo_service nx_test_conn_service)
nx_add_test(test_socket_accept_source integration/test_socket_accept_source.c nexora_activation)


# Timer parser/calendar and real-process trigger tests.
nx_add_test(test_cgroup_mount unit/test_cgroup_mount.c nexora_environment)
nx_add_test(test_service_reload integration/test_service_reload.c nexora_service)
add_dependencies(test_service_reload nx-manager)
target_compile_definitions(test_service_reload PRIVATE
                           NX_MANAGER_CLI="$<TARGET_FILE:nx-manager>")
target_include_directories(test_service_reload PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/../src/service)
nx_add_test(test_timer_config unit/test_timer_config.c nexora_timer)
nx_add_test(test_timer_unit_deps unit/test_timer_unit_deps.c nexora_timer)
nx_add_test(test_timer_calendar_edges unit/test_timer_calendar_edges.c nexora_timer)
nx_add_test(test_timer_transitions unit/test_timer_transitions.c nexora_timer)
nx_add_test(test_timer_snapshots unit/test_timer_snapshots.c nexora_timer)
nx_add_test(test_timer_runtime integration/test_timer_runtime.c nexora_timer)
nx_add_test(test_timer_runtime_extra integration/test_timer_runtime_extra.c nexora_timer)
nx_add_test(test_timer_persist_recovery integration/test_timer_persist_recovery.c nexora_timer)
nx_add_test(test_runtime integration/test_runtime.c nexora_runtime)
nx_add_test(test_scenario_runtime_dependency_restart
            scenario/test_scenario_runtime_dependency_restart.c nexora_common)
target_compile_definitions(test_scenario_runtime_dependency_restart PRIVATE
    NX_CLI="$<TARGET_FILE:nx>"
    NX_RUNTIME="$<TARGET_FILE:nx-runtime>")
add_dependencies(test_scenario_runtime_dependency_restart nx nx-runtime)
nx_add_test(test_scenario_client_disconnect
            scenario/test_scenario_client_disconnect.c nexora_common)
target_compile_definitions(test_scenario_client_disconnect PRIVATE
    NX_CLI="$<TARGET_FILE:nx>"
    NX_RUNTIME="$<TARGET_FILE:nx-runtime>")
add_dependencies(test_scenario_client_disconnect nx nx-runtime)
nx_add_test(test_scenario_start_failure
            scenario/test_scenario_start_failure.c nexora_common)
target_compile_definitions(test_scenario_start_failure PRIVATE
    NX_CLI="$<TARGET_FILE:nx>"
    NX_RUNTIME="$<TARGET_FILE:nx-runtime>")
add_dependencies(test_scenario_start_failure nx nx-runtime)
nx_add_test(test_scenario_socket_reload
            scenario/test_scenario_socket_reload.c nexora_common)
target_compile_definitions(test_scenario_socket_reload PRIVATE
    NX_CLI="$<TARGET_FILE:nx>"
    NX_RUNTIME="$<TARGET_FILE:nx-runtime>")
add_dependencies(test_scenario_socket_reload nx nx-runtime)



nx_add_test(test_runtime_recovery integration/test_runtime_recovery.c nexora_runtime)
nx_add_test(test_runtime_activation_async integration/test_runtime_activation_async.c nexora_runtime)
nx_add_test(test_socket_connection_object integration/test_socket_connection_object.c nexora_runtime)
nx_add_test(test_manager_activation_api integration/test_manager_activation_api.c nexora_service)
nx_add_test(test_ipc_credentials integration/test_ipc_credentials.c nexora_runtime)
nx_add_test(test_runtime_faults integration/test_runtime_faults.c nexora_runtime)
nx_add_test(test_phase_e5 integration/test_phase_e5.c nexora_runtime)
nx_add_test(test_socket_exec integration/test_socket_exec.c nexora_runtime)
nx_add_test(test_cleanup_retry integration/test_cleanup_retry.c nexora_runtime)
nx_add_test(test_ipc_protocol integration/test_ipc_protocol.c nexora_runtime)

# Structured JSON Lines logging: format, rotation/retention and read-side filters.
nx_add_test(test_log_format unit/test_log_format.c nexora_log)
nx_add_test(test_log_rotate unit/test_log_rotate.c nexora_log)
nx_add_test(test_log_query unit/test_log_query.c nexora_log)
# Review-driven hardening: rotation failure, multi-process framing, strict field
# parsing, follow filtering and event drain semantics.
nx_add_test(test_log_hardening unit/test_log_hardening.c nexora_service)
target_link_libraries(test_log_hardening PRIVATE nexora_log)
target_compile_definitions(test_log_hardening PRIVATE NX_LOG_CLI="$<TARGET_FILE:nx-log>")
add_dependencies(test_log_hardening nx-log)

# Read-side and event-ring edge cases (B5, C3).
nx_add_test(test_log_edges unit/test_log_edges.c nexora_service)
target_link_libraries(test_log_edges PRIVATE nexora_log)

# Real child stdout/stderr framed into the structured sink, including the
# legacy plain-text mirror for Accept=yes handlers.
nx_add_test(test_service_output integration/test_service_output.c nexora_runtime)
target_link_libraries(test_service_output PRIVATE nexora_log)

# Unified entry point and the read-only configuration checker.
nx_add_test(test_check_unit unit/test_check_unit.c nexora_check)
nx_add_test(test_check_capacity unit/test_check_capacity.c nexora_check)
nx_add_test(test_check_fix unit/test_check_fix.c nexora_check)
nx_add_test(test_nx_cli integration/test_nx_cli.c nexora_check)
target_compile_definitions(test_nx_cli PRIVATE
    NX_CLI="$<TARGET_FILE:nx>"
    NX_POWEROFF="$<TARGET_FILE_DIR:nx>/poweroff"
    NX_REBOOT="$<TARGET_FILE_DIR:nx>/reboot"
    NX_HALT="$<TARGET_FILE_DIR:nx>/halt"
    NX_SHUTDOWN="$<TARGET_FILE_DIR:nx>/shutdown")
add_dependencies(test_nx_cli nx)

nx_add_test(test_nx_init unit/test_nx_init.c nexora_common)
target_compile_definitions(test_nx_init PRIVATE NX_INIT="$<TARGET_FILE:nx-init>")
add_dependencies(test_nx_init nx-init)

nx_add_test(test_nx_ctl integration/test_nx_ctl.c nexora_check)
target_compile_definitions(test_nx_ctl PRIVATE
                            NX_CLI="$<TARGET_FILE:nx>"
                            NX_RUNTIME="$<TARGET_FILE:nx-runtime>"
                            NX_MONITOR="$<TARGET_FILE:nx-monitor>"
                            NX_POWEROFF="$<TARGET_FILE_DIR:nx>/poweroff")
add_dependencies(test_nx_ctl nx nx-runtime nx-monitor)

# Architecture guard: the core must not reach into the detection layer.
add_test(NAME core_boundary
         COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/../tools/check-core-boundary.sh)
set_tests_properties(core_boundary PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..
                         LABELS unit)
