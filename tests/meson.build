test_build_root = meson.project_build_root()
nx_bin_dir = test_build_root / 'bin'
nx_tools_dir = test_build_root / 'tools'
nx_helpers_dir = test_build_root / 'tests' / 'helpers'
nx_fixtures_dir = meson.project_source_root() / 'tests' / 'fixtures'
nx_test_workdir = test_build_root / 'tests'
test_env = ['NX_FIXTURES=' + nx_fixtures_dir, 'NX_CTEST=1']

subdir('helpers')
subdir('unit')
subdir('integration')
subdir('scenario')

bash = find_program('bash')
test(
  'core_boundary',
  bash,
  args: [meson.project_source_root() / 'tools' / 'check-core-boundary.sh'],
  workdir: meson.project_source_root(),
  suite: 'unit',
)
