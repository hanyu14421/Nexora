cmake_minimum_required(VERSION 3.16)

project(
  Nexora
  VERSION 0.1.3
  DESCRIPTION "Nexora service manager - environment detection, core environment view and PID 1 groundwork"
  LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Dinit's default build is optimized (`-Os`) unless the caller asks otherwise.
# Keep the same default here while preserving CMake's normal build types.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "MinSizeRel" CACHE STRING
      "Build type: Debug, Release, RelWithDebInfo or MinSizeRel" FORCE)
endif()

option(NEXORA_WERROR "Treat compiler warnings as errors" ON)
option(NEXORA_BUILD_TESTS "Build the unit and behaviour tests" OFF)
option(NEXORA_BUILD_DEV_TOOLS "Build module-specific diagnostic front ends" OFF)
option(NEXORA_LTO "Use link-time optimisation for optimised builds" ON)
option(NEXORA_INSTALL_SHUTDOWN_ALIASES
       "Install poweroff/reboot/halt/shutdown symlinks to nx (opt-in)" OFF)
set(NEXORA_SANITIZE "" CACHE STRING
    "Sanitizer list for the whole build, e.g. address,undefined; empty disables")

option(NEXORA_BUILD_FUZZERS "Build opt-in libFuzzer targets (Clang only)" OFF)
if(NEXORA_BUILD_FUZZERS)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "NEXORA_BUILD_FUZZERS requires Clang with libFuzzer support")
  endif()
  if(NEXORA_LTO)
    message(FATAL_ERROR "Configure fuzz builds with -DNEXORA_LTO=OFF")
  endif()
  if(NEXORA_SANITIZE)
    message(FATAL_ERROR "Do not combine NEXORA_BUILD_FUZZERS with NEXORA_SANITIZE; NSF enables ASan+UBSan itself")
  endif()
  # Instrument the production libraries as well as the harness translation
  # units. Fuzzer-no-link avoids adding a second libFuzzer main to normal
  # executables in this dedicated build tree.
  add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

set(NEXORA_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes
                    -Wmissing-prototypes -Wvla -Wpointer-arith -Wformat=2)
if(NEXORA_WERROR)
  list(APPEND NEXORA_WARNINGS -Werror)
endif()

# Keep generated executables in stable, purpose-specific directories instead
# of the build root. Multi-config generators get the same path for every
# configuration so Debug/Release/ASan layouts do not diverge.
function(nx_set_runtime_dir target dir)
  set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${dir}")
  if(CMAKE_CONFIGURATION_TYPES)
    foreach(nx_config ${CMAKE_CONFIGURATION_TYPES})
      string(TOUPPER "${nx_config}" nx_config_upper)
      set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_${nx_config_upper} "${dir}")
    endforeach()
  endif()
endfunction()

# Dinit builds with -fno-plt by default on Linux. The flag keeps calls on
# their normal relocation path instead of routing every external call through
# the PLT, which matters for the small, hot control/runtime binaries.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel|RelWithDebInfo)$")
  add_compile_options(-fno-plt)
endif()

if(NEXORA_LTO AND CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel|RelWithDebInfo)$")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT NEXORA_IPO_SUPPORTED OUTPUT NEXORA_IPO_OUTPUT)
  if(NEXORA_IPO_SUPPORTED)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
  else()
    message(WARNING "NEXORA_LTO requested but IPO is unavailable: ${NEXORA_IPO_OUTPUT}")
  endif()
endif()

if(NEXORA_SANITIZE AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-fsanitize=${NEXORA_SANITIZE} -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${NEXORA_SANITIZE})
endif()

# GCC only recognizes -Wanalyzer-fd-leak from release 13 onward. Probe the
# warning itself so 12/13/14+ and Clang all get a valid pragma guard.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
  include(CheckCCompilerFlag)
  check_c_compiler_flag("-Werror -Wanalyzer-fd-leak" NEXORA_CC_HAS_ANALYZER_FD_LEAK)
  check_c_compiler_flag("-Werror -Wanalyzer-fd-phase-mismatch" NEXORA_CC_HAS_ANALYZER_FD_PHASE)
  check_c_compiler_flag("-Werror -Wanalyzer-fd-use-without-check" NEXORA_CC_HAS_ANALYZER_FD_USE)
  if(NEXORA_CC_HAS_ANALYZER_FD_LEAK)
    add_compile_definitions(NEXORA_CC_HAS_ANALYZER_FD_LEAK=1)
  endif()
endif()

# Some toolchains define _FORTIFY_SOURCE in their built-in preamble under an
# optimization level. Inspect the compiler's own predefined macros with the
# same optimization settings before adding a fallback level; otherwise a
# second command-line definition becomes a macro-redefinition error.
set(NEXORA_FORTIFY_CHECK_FLAGS ${CMAKE_C_FLAGS})
if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
  list(APPEND NEXORA_FORTIFY_CHECK_FLAGS -O2)
elseif(CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
  list(APPEND NEXORA_FORTIFY_CHECK_FLAGS -Os)
else()
  # Debug/default builds add -Og in nx_apply_warnings(); some musl toolchains
  # only predefine _FORTIFY_SOURCE under an optimizing mode, so inspect with it.
  list(APPEND NEXORA_FORTIFY_CHECK_FLAGS -Og)
endif()
execute_process(
  COMMAND ${CMAKE_C_COMPILER} ${NEXORA_FORTIFY_CHECK_FLAGS} -x c -E -dM -
  INPUT_FILE /dev/null
  OUTPUT_VARIABLE NEXORA_PREDEFINED_MACROS
  ERROR_QUIET
  RESULT_VARIABLE NEXORA_MACRO_CHECK_RC
)
if(NEXORA_MACRO_CHECK_RC EQUAL 0 AND
   NEXORA_PREDEFINED_MACROS MATCHES "#define[ \t]+_FORTIFY_SOURCE[ \t]")
  set(NEXORA_FORTIFY_PREDEFINED TRUE)
else()
  set(NEXORA_FORTIFY_PREDEFINED FALSE)
endif()

function(nx_apply_warnings target)
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${target} PRIVATE ${NEXORA_WARNINGS})
    # glibc rejects _FORTIFY_SOURCE under -O0 ("requires compiling with
    # optimization"). Apply -Og for Debug/default builds whether the macro
    # came from our fallback or from a toolchain preamble, so __OPTIMIZE__ is
    # defined without switching to a release optimization level.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR CMAKE_BUILD_TYPE STREQUAL "")
      target_compile_options(${target} PRIVATE -Og)
    endif()
    if(NOT NEXORA_FORTIFY_PREDEFINED)
      target_compile_definitions(${target} PRIVATE _FORTIFY_SOURCE=2)
    endif()
  endif()
endfunction()

# ---------------------------------------------------------------- common layer
set(NEXORA_COMMON_SOURCES
    src/common/status.c
    src/common/error.c
    src/common/io.c
    src/common/evidence.c
    src/common/activation.c)

add_library(nexora_common STATIC ${NEXORA_COMMON_SOURCES})
add_library(Nexora::common ALIAS nexora_common)
target_include_directories(nexora_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(nexora_common PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_common)

# -------------------------------------------------------------- log layer
# Structured JSON Lines logging with size based rotation. Depends only on the
# common layer, so every component can log without pulling in the manager.
set(NEXORA_LOG_SOURCES
    src/log/log-format.c
    src/log/log.c
    src/log/log-query.c)

add_library(nexora_log STATIC ${NEXORA_LOG_SOURCES})
add_library(Nexora::log ALIAS nexora_log)
target_link_libraries(nexora_log PUBLIC nexora_common)
target_compile_definitions(nexora_log PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_log)

# --------------------------------------------------------------- event loop
# sd-event-shaped epoll loop with fixed source capacity. Independent of
# libsystemd so PID 1 keeps its minimal runtime dependency set.
set(NEXORA_EVENT_SOURCES
    src/event/event.c)

add_library(nexora_event STATIC ${NEXORA_EVENT_SOURCES})
add_library(Nexora::event ALIAS nexora_event)
target_link_libraries(nexora_event PUBLIC nexora_common)
target_compile_definitions(nexora_event PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_event)

# ----------------------------------------------------------- detection module
set(NEXORA_ENVIRONMENT_SOURCES
    src/environment/types.c
    src/environment/mountinfo.c
    src/environment/namespace.c
    src/environment/cgroup.c
    src/environment/cgroup-mount.c
    src/environment/container.c
    src/environment/container-classify.c
    src/environment/host-type.c
    src/environment/runtime.c
    src/environment/distro.c
    src/environment/architecture.c
    src/environment/libc.c
    src/environment/kernel.c
    src/environment/init.c
    src/environment/capabilities.c
    src/environment/detect.c
    src/pid1/environment.c
    src/pid1/console.c
    src/pid1/mount.c
    src/pid1/bootstrap.c
    src/pid1/signal.c
    src/pid1/reaper.c
    src/pid1/shutdown.c
    src/pid1/converge.c
    src/pid1/cgroup.c)

add_library(nexora_environment STATIC ${NEXORA_ENVIRONMENT_SOURCES})
add_library(Nexora::environment ALIAS nexora_environment)
target_link_libraries(nexora_environment PUBLIC nexora_common)
target_compile_definitions(nexora_environment PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_environment)

# ------------------------------------------------- Service Manager core facade
# The core links only the common layer: no detection code, no /proc access.
set(NEXORA_SMCORE_SOURCES
    src/core/environment.c
    src/core/policy.c)

add_library(nexora_smcore STATIC ${NEXORA_SMCORE_SOURCES})
add_library(Nexora::smcore ALIAS nexora_smcore)
target_link_libraries(nexora_smcore PUBLIC nexora_common)
nx_apply_warnings(nexora_smcore)

# Adapter: the only bridge between the core and the detection implementation.
add_library(nexora_smcore_adapter STATIC src/adapters/environment_provider.c)
add_library(Nexora::smcore_adapter ALIAS nexora_smcore_adapter)
target_link_libraries(nexora_smcore_adapter PUBLIC nexora_smcore nexora_environment)
nx_apply_warnings(nexora_smcore_adapter)

# --------------------------------------------------------- service manager
# Lifecycle, supervision, unit parsing and dependency scheduling. This is a
# normal user-space manager; PID 1 specific code stays in nexora_environment.
set(NEXORA_SERVICE_SOURCES
    src/config/unit.c
    src/config/unit-service.c
    src/config/env-file.c
    src/config/unit-syntax.c
    src/config/env-expand.c
    src/service/state.c
    src/service/process.c
    src/service/exec-prefix.c
    src/service/process-spawn.c
    src/service/manager-exec.c
    src/service/process-cgroup.c
    src/service/process-cgroup-enter.c
    src/service/process-abort.c
    src/service/dependency.c
    src/service/target.c
    src/service/graph.c
    src/service/event.c
    src/service/manager.c
    src/service/manager-load.c
    src/service/manager-state.c
    src/service/manager-units.c
    src/service/manager-start.c
    src/service/manager-event.c
    src/service/scheduler.c
    src/service/manager-plan.c
    src/service/job.c
    src/service/manager-token.c
    src/service/manager-token-ops.c
    src/service/manager-process.c
    src/service/manager-stop.c
    src/service/manager-restart.c
    src/service/manager-reload.c
    src/service/manager-activation.c
    src/service/manager-instance.c
    src/service/manager-connection-limit.c
    src/service/manager-connection-info.c
    src/service/manager-instance-output.c
    src/service/manager-lease.c
    src/service/manager-cgroup.c
    src/service/output.c)

add_library(nexora_service STATIC ${NEXORA_SERVICE_SOURCES})
add_library(Nexora::service ALIAS nexora_service)
target_link_libraries(nexora_service PUBLIC nexora_common nexora_environment nexora_log)
target_compile_definitions(nexora_service PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_service)

# ------------------------------------------------------- socket activation
set(NEXORA_ACTIVATION_SOURCES
    src/activation/socket-config.c
    src/activation/socket-config-unit.c
    src/activation/socket-config-endpoint.c
    src/activation/socket-config-options.c
    src/activation/socket-options.c
    src/activation/socket-symlinks.c
    src/activation/socket-trigger.c
    src/activation/socket-config-exec.c
    src/activation/socket.c
    src/activation/socket-poll.c
    src/activation/socket-event.c
    src/activation/socket-special.c
    src/activation/socket-close.c
    src/activation/socket-reload.c
    src/activation/socket-owner.c
    src/activation/socket-runtime.c
    src/activation/socket-import.c
    src/activation/fdholder.c
    src/activation/fdholder-owner.c
    src/activation/fdholder-entry.c
    src/activation/fdholder-wire.c
    src/activation/fdholder-access.c
    src/activation/fdholder-dump.c
    src/activation/fdholder-client.c)

add_library(nexora_activation STATIC ${NEXORA_ACTIVATION_SOURCES})
add_library(Nexora::activation ALIAS nexora_activation)
target_link_libraries(nexora_activation PUBLIC nexora_common nexora_service nexora_event)
target_compile_definitions(nexora_activation PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_activation)

# ---------------------------------------------------------------- timer units
set(NEXORA_TIMER_SOURCES
    src/timer/calendar.c
    src/timer/calendar-next.c
    src/timer/calendar-shorthand.c
    src/timer/timer-config.c
    src/timer/timezone.c
    src/timer/timer-clock.c
    src/timer/timer.c
    src/timer/timer-schedule.c
    src/timer/timer-stamp.c
    src/timer/timer-stop.c)

add_library(nexora_timer STATIC ${NEXORA_TIMER_SOURCES})
add_library(Nexora::timer ALIAS nexora_timer)
target_link_libraries(nexora_timer PUBLIC nexora_common nexora_service)
target_compile_definitions(nexora_timer PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_timer)

# ---------------------------------------------------------- unified runtime
set(NEXORA_RUNTIME_SOURCES
    src/runtime/ipc.c
    src/runtime/ipc-command.c
    src/runtime/runtime.c
    src/runtime/runtime-graph.c
    src/runtime/runtime-activation.c
    src/runtime/runtime-event.c
    src/runtime/runtime-socket-exec.c
    src/runtime/runtime-init.c
    src/runtime/recovery.c
    src/runtime/shutdown.c)

add_library(nexora_runtime STATIC ${NEXORA_RUNTIME_SOURCES})
add_library(Nexora::runtime ALIAS nexora_runtime)
target_link_libraries(nexora_runtime PUBLIC nexora_common nexora_service nexora_activation nexora_timer)
target_compile_definitions(nexora_runtime PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_runtime)

# ---------------------------------------------------------- config checking
# Read-only verification of Service, Socket and Timer units. It reads the same
# parsers the runtime uses, so a verification pass cannot drift from what the
# manager accepts.
set(NEXORA_CHECK_SOURCES
    src/check/check-report.c
    src/check/check-unit.c
    src/check/check-scan.c
    src/check/check-cli.c
    src/check/check-fix.c
    src/check/check-fix-io.c)

add_library(nexora_check STATIC ${NEXORA_CHECK_SOURCES})
add_library(Nexora::check ALIAS nexora_check)
target_link_libraries(nexora_check PUBLIC nexora_common nexora_service nexora_activation
                                     nexora_timer)
target_compile_definitions(nexora_check PRIVATE _POSIX_C_SOURCE=200809L)
nx_apply_warnings(nexora_check)

# ---------------------------------------------------------------- executables
# Five release executables (plus four shutdown aliases to nx):
#   nx-init     dedicated PID 1 entry point (early mounts + manager)
#   nx-runtime  manager + socket + timer + IPC daemon
#   nx          unified control/query entry point
#   nx-check    read-only unit checker
#   nx-monitor  runtime event stream subscriber
add_executable(nx
    src/cli/nx.c
    src/cli/nx-ctl.c
    src/cli/shutdown-alias.c
    src/cli/log.c
    src/cli/env-report.c
    src/cli/core-view.c
    src/cli/service-manager.c
    src/cli/activation.c
    src/cli/timer.c
    src/cli/fdholder.c)
target_link_libraries(nx PRIVATE
    nexora_check nexora_log nexora_environment nexora_smcore_adapter
    nexora_service nexora_activation nexora_timer)
nx_apply_warnings(nx)
nx_set_runtime_dir(nx "${CMAKE_BINARY_DIR}/bin")

# dinit-style shutdown command names are aliases to nx, not separate ELF
# binaries: argv[0] selects `nx ctl shutdown <action>`. This keeps the release
# set at five executables while providing the familiar command names.
if(UNIX)
    add_custom_command(TARGET nx POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_FILE_DIR:nx>/poweroff"
            "$<TARGET_FILE_DIR:nx>/reboot"
            "$<TARGET_FILE_DIR:nx>/halt"
            "$<TARGET_FILE_DIR:nx>/shutdown"
        COMMAND ${CMAKE_COMMAND} -E create_symlink nx
            "$<TARGET_FILE_DIR:nx>/poweroff"
        COMMAND ${CMAKE_COMMAND} -E create_symlink nx
            "$<TARGET_FILE_DIR:nx>/reboot"
        COMMAND ${CMAKE_COMMAND} -E create_symlink nx
            "$<TARGET_FILE_DIR:nx>/halt"
        COMMAND ${CMAKE_COMMAND} -E create_symlink nx
            "$<TARGET_FILE_DIR:nx>/shutdown"
        COMMENT "Creating dinit-style shutdown command aliases")
endif()

add_executable(nx-check src/cli/nx-check.c)
target_link_libraries(nx-check PRIVATE nexora_check)
nx_apply_warnings(nx-check)
nx_set_runtime_dir(nx-check "${CMAKE_BINARY_DIR}/bin")

add_executable(nx-monitor src/cli/nx-monitor.c src/cli/nx-ctl.c)
nx_apply_warnings(nx-monitor)
nx_set_runtime_dir(nx-monitor "${CMAKE_BINARY_DIR}/bin")

add_library(nexora_cli_runtime STATIC src/cli/runtime.c src/cli/recovery-prompt.c)
target_link_libraries(nexora_cli_runtime PUBLIC nexora_runtime nexora_environment)
nx_apply_warnings(nexora_cli_runtime)

add_executable(nx-runtime src/cli/runtime-main.c)
target_link_libraries(nx-runtime PRIVATE nexora_cli_runtime)
nx_apply_warnings(nx-runtime)
nx_set_runtime_dir(nx-runtime "${CMAKE_BINARY_DIR}/bin")

add_executable(nx-init src/cli/nx-init.c)
target_link_libraries(nx-init PRIVATE nexora_cli_runtime)
nx_apply_warnings(nx-init)
nx_set_runtime_dir(nx-init "${CMAKE_BINARY_DIR}/bin")

install(TARGETS nx nx-check nx-monitor nx-runtime nx-init RUNTIME DESTINATION bin)

if(UNIX)
    add_custom_target(uninstall-shutdown-aliases
        COMMAND ${CMAKE_COMMAND}
            "-DALIAS_DIR=$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/uninstall-shutdown-aliases.cmake"
        COMMENT "Removing Nexora-owned shutdown command aliases")
endif()

if(UNIX AND NEXORA_INSTALL_SHUTDOWN_ALIASES)
    install(CODE [[
        set(alias_dir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin")
        file(MAKE_DIRECTORY "${alias_dir}")
        foreach(alias poweroff reboot halt shutdown)
            set(alias_path "${alias_dir}/${alias}")
            if(IS_SYMLINK "${alias_path}")
                file(READ_SYMLINK "${alias_path}" existing_target)
                if(existing_target STREQUAL "nx")
                    continue()
                endif()
                message(FATAL_ERROR
                    "refusing to replace existing ${alias} symlink -> ${existing_target}")
            elseif(EXISTS "${alias_path}")
                message(FATAL_ERROR
                    "refusing to replace existing ${alias} file; uninstall it first")
            endif()
            execute_process(COMMAND ${CMAKE_COMMAND} -E create_symlink nx
                "${alias_path}" RESULT_VARIABLE link_result)
            if(NOT link_result EQUAL 0)
                message(FATAL_ERROR "failed to install ${alias} alias")
            endif()
        endforeach()
    ]])
endif()

# The module front ends are compiled into `nx` above, so Release and Debug
# builds expose the same functionality without extra executables. These targets
# are thin standalone wrappers for tests and `make dev`; none of them is installed,
# keeping the release set at five binaries.
if(NEXORA_BUILD_DEV_TOOLS OR NEXORA_BUILD_TESTS)
  add_executable(nx-envinfo src/cli/env-report.c)
  target_compile_definitions(nx-envinfo PRIVATE NX_FRONTEND_STANDALONE=1)
  target_link_libraries(nx-envinfo PRIVATE nexora_environment)
  nx_apply_warnings(nx-envinfo)
  nx_set_runtime_dir(nx-envinfo "${CMAKE_BINARY_DIR}/tools")

  add_executable(nx-manager src/cli/service-manager.c)
  target_compile_definitions(nx-manager PRIVATE NX_FRONTEND_STANDALONE=1)
  target_link_libraries(nx-manager PRIVATE nexora_service)
  nx_apply_warnings(nx-manager)
  nx_set_runtime_dir(nx-manager "${CMAKE_BINARY_DIR}/tools")

  add_executable(nx-fdholder src/cli/fdholder.c)
  target_compile_definitions(nx-fdholder PRIVATE NX_FRONTEND_STANDALONE=1)
  target_link_libraries(nx-fdholder PRIVATE nexora_activation)
  nx_apply_warnings(nx-fdholder)
  nx_set_runtime_dir(nx-fdholder "${CMAKE_BINARY_DIR}/tools")

  add_executable(nx-log src/cli/log.c src/cli/nx-log-main.c)
  target_link_libraries(nx-log PRIVATE nexora_log)
  nx_apply_warnings(nx-log)
  nx_set_runtime_dir(nx-log "${CMAKE_BINARY_DIR}/tools")
endif()

if(NEXORA_BUILD_DEV_TOOLS)
  add_executable(nx-core-view src/cli/core-view.c)
  target_compile_definitions(nx-core-view PRIVATE NX_FRONTEND_STANDALONE=1)
  target_link_libraries(nx-core-view PRIVATE nexora_smcore_adapter)
  nx_apply_warnings(nx-core-view)
  nx_set_runtime_dir(nx-core-view "${CMAKE_BINARY_DIR}/tools")

  add_executable(nx-activate src/cli/activation.c)
  target_compile_definitions(nx-activate PRIVATE NX_FRONTEND_STANDALONE=1)
  target_link_libraries(nx-activate PRIVATE nexora_activation)
  nx_apply_warnings(nx-activate)
  nx_set_runtime_dir(nx-activate "${CMAKE_BINARY_DIR}/tools")

  add_executable(nx-timer src/cli/timer.c)
  target_compile_definitions(nx-timer PRIVATE NX_FRONTEND_STANDALONE=1)
  target_link_libraries(nx-timer PRIVATE nexora_timer)
  nx_apply_warnings(nx-timer)
  nx_set_runtime_dir(nx-timer "${CMAKE_BINARY_DIR}/tools")
endif()

if(NEXORA_BUILD_FUZZERS)
  add_executable(nx-fuzz-unit fuzz/unit_parser.c)
  target_link_libraries(nx-fuzz-unit PRIVATE nexora_service)
  target_compile_definitions(nx-fuzz-unit PRIVATE _POSIX_C_SOURCE=200809L)
  nx_apply_warnings(nx-fuzz-unit)
  target_link_options(nx-fuzz-unit PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-mountinfo fuzz/mountinfo_parser.c)
  target_link_libraries(nx-fuzz-mountinfo PRIVATE nexora_environment)
  nx_apply_warnings(nx-fuzz-mountinfo)
  target_link_options(nx-fuzz-mountinfo PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-lifecycle fuzz/lifecycle_sequence.c)
  target_link_libraries(nx-fuzz-lifecycle PRIVATE nexora_service)
  nx_apply_warnings(nx-fuzz-lifecycle)
  target_link_options(nx-fuzz-lifecycle PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-timer-transitions fuzz/timer_transitions.c)
  target_include_directories(nx-fuzz-timer-transitions PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/src/timer)
  target_link_libraries(nx-fuzz-timer-transitions PRIVATE nexora_timer)
  nx_apply_warnings(nx-fuzz-timer-transitions)
  target_link_options(nx-fuzz-timer-transitions PRIVATE
                      -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-event-bus fuzz/event_bus.c)
  target_link_libraries(nx-fuzz-event-bus PRIVATE nexora_service)
  nx_apply_warnings(nx-fuzz-event-bus)
  target_link_options(nx-fuzz-event-bus PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-cgroup fuzz/cgroup_parser.c)
  target_link_libraries(nx-fuzz-cgroup PRIVATE nexora_environment)
  nx_apply_warnings(nx-fuzz-cgroup)
  target_link_options(nx-fuzz-cgroup PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-calendar fuzz/calendar_parser.c)
  target_link_libraries(nx-fuzz-calendar PRIVATE nexora_timer)
  nx_apply_warnings(nx-fuzz-calendar)
  target_link_options(nx-fuzz-calendar PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-fdholder-wire fuzz/fdholder_wire.c)
  target_include_directories(nx-fuzz-fdholder-wire PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/src/activation)
  target_link_libraries(nx-fuzz-fdholder-wire PRIVATE nexora_activation)
  nx_apply_warnings(nx-fuzz-fdholder-wire)
  target_link_options(nx-fuzz-fdholder-wire PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-ipc-command fuzz/ipc_command.c)
  target_include_directories(nx-fuzz-ipc-command PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime)
  target_link_libraries(nx-fuzz-ipc-command PRIVATE nexora_runtime)
  nx_apply_warnings(nx-fuzz-ipc-command)
  target_link_options(nx-fuzz-ipc-command PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-socket-import fuzz/socket_import.c)
  target_include_directories(nx-fuzz-socket-import PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/src/activation)
  target_link_libraries(nx-fuzz-socket-import PRIVATE nexora_activation)
  nx_apply_warnings(nx-fuzz-socket-import)
  target_link_options(nx-fuzz-socket-import PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-recovery-requests fuzz/recovery_requests.c)
  target_link_libraries(nx-fuzz-recovery-requests PRIVATE nexora_runtime)
  nx_apply_warnings(nx-fuzz-recovery-requests)
  target_link_options(nx-fuzz-recovery-requests PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-manager-tokens fuzz/manager_tokens.c)
  target_include_directories(nx-fuzz-manager-tokens PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/src/service)
  target_link_libraries(nx-fuzz-manager-tokens PRIVATE nexora_service)
  nx_apply_warnings(nx-fuzz-manager-tokens)
  target_link_options(nx-fuzz-manager-tokens PRIVATE -fsanitize=fuzzer,address,undefined)

  add_executable(nx-fuzz-manager-policy fuzz/manager_policy.c)
  target_include_directories(nx-fuzz-manager-policy PRIVATE
                             ${CMAKE_CURRENT_SOURCE_DIR}/src/service)
  target_link_libraries(nx-fuzz-manager-policy PRIVATE nexora_service)
  nx_apply_warnings(nx-fuzz-manager-policy)
  target_link_options(nx-fuzz-manager-policy PRIVATE -fsanitize=fuzzer,address,undefined)

  # Fuzz harnesses are verification programs, not product or dev-tool output.
  # Keep them out of the build root while preserving the target names used by
  # the manual Fuzz workflows.
  set(nx_fuzz_targets
      nx-fuzz-unit nx-fuzz-mountinfo nx-fuzz-lifecycle nx-fuzz-timer-transitions
      nx-fuzz-event-bus nx-fuzz-cgroup nx-fuzz-calendar nx-fuzz-fdholder-wire
      nx-fuzz-ipc-command nx-fuzz-socket-import nx-fuzz-recovery-requests
      nx-fuzz-manager-tokens nx-fuzz-manager-policy)
  foreach(nx_fuzz_target IN LISTS nx_fuzz_targets)
    nx_set_runtime_dir(${nx_fuzz_target} "${CMAKE_BINARY_DIR}/tests/fuzz")
  endforeach()
endif()

if(NEXORA_BUILD_TESTS)
  include(CTest)
  enable_testing()
  add_subdirectory(tests)
endif()
