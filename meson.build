project(
  'Nexora',
  'c',
  version: '0.1.3',
  meson_version: '>=1.1.0',
  default_options: [
    'c_std=c11',
    'warning_level=0',
    'buildtype=minsize',
    'b_lto=true',
    'b_pie=true',
  ],
)

cc = meson.get_compiler('c')
fs = import('fs')

buildtype = get_option('buildtype')
optimised = buildtype == 'release' or buildtype == 'debugoptimized' or buildtype == 'minsize'
linux = host_machine.system() == 'linux'
gcc_or_clang = cc.get_id() == 'gcc' or cc.get_id() == 'clang'

warnings = [
  '-Wall', '-Wextra', '-Wpedantic', '-Wshadow', '-Wstrict-prototypes',
  '-Wmissing-prototypes', '-Wvla', '-Wpointer-arith', '-Wformat=2',
]
if get_option('nx_werror')
  warnings += ['-Werror']
endif

project_args = []
if gcc_or_clang
  project_args += warnings
endif
if cc.get_id() == 'gcc'
  # GCC 13 and later support -Wanalyzer-fd-leak; guard the false-positive
  # suppression pragmas in src/runtime/ipc.c so older GCC stays warning-free.
  if cc.get_supported_arguments('-Wanalyzer-fd-leak').length() > 0
    project_args += ['-DNEXORA_CC_HAS_ANALYZER_FD_LEAK=1']
  endif
endif
if buildtype == 'debug'
  # glibc rejects _FORTIFY_SOURCE under -O0, so Debug keeps an optimising
  # level while still producing debug information.
  project_args += ['-Og']
endif
if linux and optimised
  # Keep external calls on their normal relocation path only in optimised
  # builds, matching Dinit's default.
  project_args += ['-fno-plt']
endif
if gcc_or_clang
  # Some musl toolchains predefine _FORTIFY_SOURCE in their compiler
  # preamble under an optimizing mode. Inspect the compiler's own macros with
  # the same optimization settings before adding a fallback; otherwise a
  # second command-line definition is a macro-redefinition error.
  fortify_opt = buildtype == 'debug' ? '-Og' : '-O2'
  fortify_check = run_command(
    'sh', '-c', 'printf "" | "$0" ' + fortify_opt + ' -x c -E -dM -',
    cc.cmd_array()[0],
    check: false,
  )
  if not fortify_check.stdout().contains('#define _FORTIFY_SOURCE')
    project_args += ['-D_FORTIFY_SOURCE=2']
  endif
endif
fuzzers = get_option('fuzzers')
if fuzzers
  if cc.get_id() != 'clang'
    error('fuzzers=true requires Clang with libFuzzer support')
  endif
  if get_option('b_lto')
    error('configure fuzz builds with -Db_lto=false')
  endif
  if get_option('b_sanitize') != 'none'
    error('do not combine fuzzers=true with b_sanitize; the fuzz build enables ASan+UBSan itself')
  endif
  # Instrument production libraries as well as harness translation units.
  # fuzzer-no-link avoids a second libFuzzer main in normal executables.
  # AArch64 kernels with a 39-bit user VA cannot map ASan's 4 TiB shadow;
  # allow UBSan-only or sanitizer-free fuzz builds there.
  fuzz_sanitizers = get_option('fuzz_sanitizers')
  if fuzz_sanitizers == 'none'
    fuzz_compile_sanitizers = ['-fsanitize=fuzzer-no-link']
    fuzz_link_sanitizers = []
    fuzz_sanitize_suffix = ''
  else
    fuzz_compile_sanitizers = ['-fsanitize=fuzzer-no-link,' + fuzz_sanitizers]
    fuzz_link_sanitizers = ['-fsanitize=' + fuzz_sanitizers]
    fuzz_sanitize_suffix = ',' + fuzz_sanitizers
  endif
  add_project_arguments(
    fuzz_compile_sanitizers + ['-fno-omit-frame-pointer'],
    language: 'c',
  )
  if fuzz_link_sanitizers.length() > 0
    add_project_link_arguments(fuzz_link_sanitizers, language: 'c')
  endif
endif

add_project_arguments(project_args, language: 'c')
add_project_arguments(['-D_POSIX_C_SOURCE=200809L'], language: 'c')

inc_root = include_directories('include')
inc_activation = include_directories('src/activation')
inc_runtime = include_directories('src/runtime')
inc_service = include_directories('src/service')
inc_timer = include_directories('src/timer')
inc_tests = include_directories('tests')

# ---------------------------------------------------------------- common layer
lib_common = static_library(
  'nexora_common',
  files(
    'src/common/status.c',
    'src/common/error.c',
    'src/common/io.c',
    'src/common/evidence.c',
    'src/common/activation.c',
  ),
  include_directories: inc_root,
)
dep_common = declare_dependency(link_with: lib_common, include_directories: inc_root)

# ------------------------------------------------------------------- log layer
lib_log = static_library(
  'nexora_log',
  files('src/log/log-format.c', 'src/log/log.c', 'src/log/log-query.c'),
  include_directories: inc_root,
  dependencies: dep_common,
)
dep_log = declare_dependency(link_with: lib_log, include_directories: inc_root, dependencies: dep_common)

# ---------------------------------------------------------------- event loop
lib_event = static_library(
  'nexora_event',
  files('src/event/event.c'),
  include_directories: inc_root,
  dependencies: dep_common,
)
dep_event = declare_dependency(link_with: lib_event, include_directories: inc_root, dependencies: dep_common)

# ------------------------------------------------------------ detection module
lib_environment = static_library(
  'nexora_environment',
  files(
    'src/environment/types.c',
    'src/environment/mountinfo.c',
    'src/environment/namespace.c',
    'src/environment/cgroup.c',
    'src/environment/cgroup-mount.c',
    'src/environment/container.c',
    'src/environment/container-classify.c',
    'src/environment/host-type.c',
    'src/environment/runtime.c',
    'src/environment/distro.c',
    'src/environment/architecture.c',
    'src/environment/libc.c',
    'src/environment/kernel.c',
    'src/environment/init.c',
    'src/environment/capabilities.c',
    'src/environment/detect.c',
    'src/pid1/environment.c',
    'src/pid1/console.c',
    'src/pid1/mount.c',
    'src/pid1/bootstrap.c',
    'src/pid1/signal.c',
    'src/pid1/reaper.c',
    'src/pid1/shutdown.c',
    'src/pid1/converge.c',
    'src/pid1/cgroup.c',
  ),
  include_directories: inc_root,
  dependencies: dep_common,
)
dep_environment = declare_dependency(link_with: lib_environment, include_directories: inc_root, dependencies: dep_common)

# -------------------------------------------------------- Service Manager core
lib_smcore = static_library(
  'nexora_smcore',
  files('src/core/environment.c', 'src/core/policy.c'),
  include_directories: inc_root,
  dependencies: dep_common,
)
dep_smcore = declare_dependency(link_with: lib_smcore, include_directories: inc_root, dependencies: dep_common)

lib_smcore_adapter = static_library(
  'nexora_smcore_adapter',
  files('src/adapters/environment_provider.c'),
  include_directories: inc_root,
  dependencies: [dep_smcore, dep_environment],
)
dep_smcore_adapter = declare_dependency(
  link_with: lib_smcore_adapter,
  include_directories: inc_root,
  dependencies: [dep_smcore, dep_environment],
)

# -------------------------------------------------------- service manager
lib_service = static_library(
  'nexora_service',
  files(
    'src/config/unit.c',
    'src/config/unit-service.c',
    'src/config/env-file.c',
    'src/config/unit-syntax.c',
    'src/config/env-expand.c',
    'src/service/state.c',
    'src/service/process.c',
    'src/service/exec-prefix.c',
    'src/service/process-spawn.c',
    'src/service/manager-exec.c',
    'src/service/process-cgroup.c',
    'src/service/process-cgroup-enter.c',
    'src/service/process-abort.c',
    'src/service/dependency.c',
    'src/service/target.c',
    'src/service/graph.c',
    'src/service/event.c',
    'src/service/manager.c',
    'src/service/manager-load.c',
    'src/service/manager-state.c',
    'src/service/manager-units.c',
    'src/service/manager-start.c',
    'src/service/manager-event.c',
    'src/service/scheduler.c',
    'src/service/manager-plan.c',
    'src/service/job.c',
    'src/service/job-wait.c',
    'src/service/manager-token.c',
    'src/service/manager-token-ops.c',
    'src/service/manager-process.c',
    'src/service/manager-stop.c',
    'src/service/manager-restart.c',
    'src/service/manager-reload.c',
    'src/service/manager-activation.c',
    'src/service/manager-instance.c',
    'src/service/manager-connection-limit.c',
    'src/service/manager-connection-info.c',
    'src/service/manager-instance-output.c',
    'src/service/manager-lease.c',
    'src/service/manager-cgroup.c',
    'src/service/output.c',
  ),
  include_directories: inc_root,
  dependencies: [dep_common, dep_environment, dep_log],
)
dep_service = declare_dependency(
  link_with: lib_service,
  include_directories: inc_root,
  dependencies: [dep_common, dep_environment, dep_log],
)

# -------------------------------------------------------- socket activation
lib_activation = static_library(
  'nexora_activation',
  files(
    'src/activation/socket-config.c',
    'src/activation/socket-config-unit.c',
    'src/activation/socket-config-endpoint.c',
    'src/activation/socket-config-options.c',
    'src/activation/socket-options.c',
    'src/activation/socket-symlinks.c',
    'src/activation/socket-trigger.c',
    'src/activation/socket-config-exec.c',
    'src/activation/socket.c',
    'src/activation/socket-poll.c',
    'src/activation/socket-event.c',
    'src/activation/socket-special.c',
    'src/activation/socket-close.c',
    'src/activation/socket-reload.c',
    'src/activation/socket-owner.c',
    'src/activation/socket-runtime.c',
    'src/activation/socket-import.c',
    'src/activation/fdholder.c',
    'src/activation/fdholder-owner.c',
    'src/activation/fdholder-entry.c',
    'src/activation/fdholder-wire.c',
    'src/activation/fdholder-access.c',
    'src/activation/fdholder-dump.c',
    'src/activation/fdholder-client.c',
  ),
  include_directories: inc_root,
  dependencies: [dep_common, dep_service, dep_event],
)
dep_activation = declare_dependency(
  link_with: lib_activation,
  include_directories: inc_root,
  dependencies: [dep_common, dep_service, dep_event],
)

# --------------------------------------------------------------- timer units
lib_timer = static_library(
  'nexora_timer',
  files(
    'src/timer/calendar.c',
    'src/timer/calendar-next.c',
    'src/timer/calendar-shorthand.c',
    'src/timer/timer-config.c',
    'src/timer/timezone.c',
    'src/timer/timer-clock.c',
    'src/timer/timer.c',
    'src/timer/timer-schedule.c',
    'src/timer/timer-stamp.c',
    'src/timer/timer-stop.c',
  ),
  include_directories: inc_root,
  dependencies: [dep_common, dep_service],
)
dep_timer = declare_dependency(
  link_with: lib_timer,
  include_directories: inc_root,
  dependencies: [dep_common, dep_service],
)

# ----------------------------------------------------------- unified runtime
lib_runtime = static_library(
  'nexora_runtime',
  files(
    'src/runtime/ipc.c',
    'src/runtime/ipc-command.c',
    'src/runtime/runtime.c',
    'src/runtime/runtime-graph.c',
    'src/runtime/runtime-activation.c',
    'src/runtime/runtime-event.c',
    'src/runtime/runtime-socket-exec.c',
    'src/runtime/runtime-init.c',
    'src/runtime/recovery.c',
    'src/runtime/shutdown.c',
  ),
  include_directories: inc_root,
  dependencies: [dep_common, dep_service, dep_activation, dep_timer],
)
dep_runtime = declare_dependency(
  link_with: lib_runtime,
  include_directories: inc_root,
  dependencies: [dep_common, dep_service, dep_activation, dep_timer],
)

# ------------------------------------------------------------ config checking
lib_check = static_library(
  'nexora_check',
  files(
    'src/check/check-report.c',
    'src/check/check-unit.c',
    'src/check/check-scan.c',
    'src/check/check-cli.c',
    'src/check/check-fix.c',
    'src/check/check-fix-io.c',
  ),
  include_directories: inc_root,
  dependencies: [dep_common, dep_service, dep_activation, dep_timer],
)
dep_check = declare_dependency(
  link_with: lib_check,
  include_directories: inc_root,
  dependencies: [dep_common, dep_service, dep_activation, dep_timer],
)

lib_cli_runtime = static_library(
  'nexora_cli_runtime',
  files('src/cli/runtime.c', 'src/cli/recovery-prompt.c'),
  include_directories: inc_root,
  dependencies: [dep_runtime, dep_environment],
)
dep_cli_runtime = declare_dependency(
  link_with: lib_cli_runtime,
  include_directories: inc_root,
  dependencies: [dep_runtime, dep_environment],
)

# Output layout: bin/ holds the five installed products and the four shutdown
# aliases; tools/ holds non-installed diagnostic front ends; tests/ mirrors the
# source test tree.
subdir('bin')
subdir('tools')

if get_option('tests')
  subdir('tests')
endif

if get_option('fuzzers')
  if not fs.is_dir('fuzz') or not fs.is_dir('tests/fuzz')
    error('fuzzers=true requires fuzz/ and tests/fuzz/ directories')
  endif
  subdir('tests/fuzz')
endif

summary({
  'build type': buildtype,
  'tests': get_option('tests'),
  'dev tools': get_option('dev_tools'),
  'shutdown aliases': get_option('install_shutdown_aliases'),
  'fuzzers': get_option('fuzzers'),
}, section: 'Nexora')
