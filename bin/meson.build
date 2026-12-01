nx_exe = executable(
  'nx',
  files(
    '../src/cli/nx.c',
    '../src/cli/nx-ctl.c',
    '../src/cli/shutdown-alias.c',
    '../src/cli/log.c',
    '../src/cli/env-report.c',
    '../src/cli/core-view.c',
    '../src/cli/service-manager.c',
    '../src/cli/activation.c',
    '../src/cli/timer.c',
    '../src/cli/fdholder.c',
  ),
  include_directories: inc_root,
  dependencies: [
    dep_check, dep_log, dep_environment, dep_smcore_adapter,
    dep_service, dep_activation, dep_timer,
  ],
  install: true,
  install_dir: get_option('bindir'),
)

nx_check_exe = executable(
  'nx-check',
  files('../src/cli/nx-check.c'),
  include_directories: inc_root,
  dependencies: dep_check,
  install: true,
  install_dir: get_option('bindir'),
)

nx_monitor_exe = executable(
  'nx-monitor',
  files('../src/cli/nx-monitor.c', '../src/cli/nx-ctl.c'),
  include_directories: inc_root,
  dependencies: dep_check,
  install: true,
  install_dir: get_option('bindir'),
)

nx_runtime_exe = executable(
  'nx-runtime',
  files('../src/cli/runtime-main.c'),
  include_directories: inc_root,
  dependencies: dep_cli_runtime,
  install: true,
  install_dir: get_option('bindir'),
)

nx_init_exe = executable(
  'nx-init',
  files('../src/cli/nx-init.c'),
  include_directories: inc_root,
  dependencies: dep_cli_runtime,
  install: true,
  install_dir: get_option('bindir'),
)

# argv[0] selects `nx ctl shutdown <action>`; no extra ELF binaries.
foreach alias_name : ['poweroff', 'reboot', 'halt', 'shutdown']
  custom_target(
    'shutdown_alias_' + alias_name,
    output: alias_name,
    command: [find_program('ln'), '-sf', 'nx', '@OUTPUT@'],
    depends: nx_exe,
    build_by_default: true,
  )
endforeach

if get_option('install_shutdown_aliases')
  foreach alias_name : ['poweroff', 'reboot', 'halt', 'shutdown']
    install_symlink(
      alias_name,
      pointing_to: 'nx',
      install_dir: get_option('bindir'),
    )
  endforeach
endif
