if get_option('dev_tools') or get_option('tests')
  nx_envinfo_exe = executable(
    'nx-envinfo',
    files('../src/cli/env-report.c'),
    include_directories: inc_root,
    c_args: ['-DNX_FRONTEND_STANDALONE=1'],
    dependencies: dep_environment,
  )

  nx_manager_exe = executable(
    'nx-manager',
    files('../src/cli/service-manager.c'),
    include_directories: inc_root,
    c_args: ['-DNX_FRONTEND_STANDALONE=1'],
    dependencies: dep_service,
  )

  nx_fdholder_exe = executable(
    'nx-fdholder',
    files('../src/cli/fdholder.c'),
    include_directories: inc_root,
    c_args: ['-DNX_FRONTEND_STANDALONE=1'],
    dependencies: dep_activation,
  )

  nx_log_exe = executable(
    'nx-log',
    files('../src/cli/log.c', '../src/cli/nx-log-main.c'),
    include_directories: inc_root,
    dependencies: dep_log,
  )
endif

if get_option('dev_tools')
  nx_core_view_exe = executable(
    'nx-core-view',
    files('../src/cli/core-view.c'),
    include_directories: inc_root,
    c_args: ['-DNX_FRONTEND_STANDALONE=1'],
    dependencies: dep_smcore_adapter,
  )

  nx_activate_exe = executable(
    'nx-activate',
    files('../src/cli/activation.c'),
    include_directories: inc_root,
    c_args: ['-DNX_FRONTEND_STANDALONE=1'],
    dependencies: dep_activation,
  )

  nx_timer_exe = executable(
    'nx-timer',
    files('../src/cli/timer.c'),
    include_directories: inc_root,
    c_args: ['-DNX_FRONTEND_STANDALONE=1'],
    dependencies: dep_timer,
  )
endif
