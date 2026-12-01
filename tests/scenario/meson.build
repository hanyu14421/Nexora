scenario_common_args = [
  '-DNX_CLI="' + nx_bin_dir / 'nx' + '"',
  '-DNX_RUNTIME="' + nx_bin_dir / 'nx-runtime' + '"',
]
scenario_specs = [
  'test_scenario_runtime_dependency_restart',
  'test_scenario_client_disconnect',
  'test_scenario_start_failure',
  'test_scenario_socket_reload',
]

foreach spec : scenario_specs
  scenario_exe = executable(
    spec,
    spec + '.c',
    include_directories: [inc_tests],
    dependencies: [dep_common],
    c_args: ['-U_FORTIFY_SOURCE'] + scenario_common_args,
  )
  test(
    spec,
    scenario_exe,
    env: test_env,
    workdir: nx_test_workdir,
    suite: 'scenario',
    timeout: 60,
  )
endforeach
