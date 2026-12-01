/* systemd-style unit configuration, limited to an explicit supported subset.
 *
 * Supported sections: [Unit], [Service].
 * Supported directives (see docs/service-manager.md):
 *   [Unit]    Description, Requires, Wants, After, Before, Conflicts
 *   [Service] Type=simple, ExecStart, ExecStop, ExecReload, Restart,
 *             RestartSec, TimeoutStartSec, TimeoutStopSec, RunInCgroup,
 *             StartLimitBurst, StartLimitIntervalSec, Environment,
 *             WorkingDirectory, Umask
 *
 * Anything else is a parse error: the parser never silently ignores a
 * directive, and never pretends to be a full systemd implementation.
 */
#ifndef NEXORA_CONFIG_UNIT_H
#define NEXORA_CONFIG_UNIT_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_UNIT_NAME_MAX 48
#define NX_UNIT_DESC_MAX 128
#define NX_UNIT_CMD_MAX 512
#define NX_UNIT_CGROUP_MAX 256
#define NX_UNIT_ENV_MAX 16
#define NX_UNIT_ENV_ITEM_MAX 256
#define NX_UNIT_ENV_FILE_MAX 4
#define NX_UNIT_ENV_FILE_PATH_MAX 256
#define NX_UNIT_CWD_MAX 256
#define NX_UNIT_DEPS_MAX 8
/* FHS-style service PATH; sbin included because unit commands often need it. */
#define NX_DEFAULT_PATH "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
#define NX_UNIT_MAX 32

typedef enum {
    NX_RESTART_NO = 0,
    NX_RESTART_ON_FAILURE,
    NX_RESTART_ALWAYS
} nx_restart_policy;

/* Nexora-native lifecycle semantics, declared in [Lifecycle]. This is not a
 * systemd Type= alias: the kind fixes both readiness and what the manager
 * owns after the start transition completes. */
typedef enum {
    NX_UNIT_KIND_PROCESS = 0,  /* one supervised long-lived process */
    NX_UNIT_KIND_SCRIPTED,     /* start command exits 0; unit remains active */
    NX_UNIT_KIND_INTERNAL,     /* no process; active until stopped */
    NX_UNIT_KIND_GROUP         /* no process; active aggregate of dependencies */
} nx_unit_kind;

typedef enum {
    NX_UNIT_READY_EXEC = 0,    /* ready when exec handshake succeeds */
    NX_UNIT_READY_EXIT,        /* ready when the start command exits 0 */
    NX_UNIT_READY_IMMEDIATE    /* ready without running a command */
} nx_unit_ready;

typedef struct {
    char name[NX_UNIT_NAME_MAX];
    char description[NX_UNIT_DESC_MAX];
    char exec_start[NX_UNIT_CMD_MAX];
    char exec_stop[NX_UNIT_CMD_MAX];
    char exec_reload[NX_UNIT_CMD_MAX];
    /* dinit-compatible limited cgroup placement: an existing cgroup path,
     * resolved through the shared mountinfo discovery (absolute membership
     * path, controller-prefixed on v1) or the manager's own single hierarchy
     * cgroup (relative). Empty means automatic v2 containment. */
    char run_in_cgroup[NX_UNIT_CGROUP_MAX];
    /* KEY=VALUE entries applied after the inherited environment and before
     * exec. Keys are validated; values are literal, with no shell expansion. */
    char environment[NX_UNIT_ENV_MAX][NX_UNIT_ENV_ITEM_MAX];
    size_t environment_count;
    /* EnvironmentFile= paths are read at parse time. Values from files rank
     * below explicit Environment= entries; a leading '-' makes a missing file
     * optional. Paths are absolute and are never shell-expanded. */
    char environment_file[NX_UNIT_ENV_FILE_MAX][NX_UNIT_ENV_FILE_PATH_MAX];
    bool environment_file_optional[NX_UNIT_ENV_FILE_MAX];
    int environment_file_line[NX_UNIT_ENV_FILE_MAX];
    size_t environment_file_count;
    char working_directory[NX_UNIT_CWD_MAX];
    bool has_working_directory;
    bool working_directory_optional;
    bool has_umask;
    unsigned umask;
    bool has_exec_stop;
    bool has_exec_reload;

    nx_unit_kind kind;
    nx_unit_ready ready;

    nx_restart_policy restart;
    unsigned restart_sec;
    bool has_restart_sec; /* the file sets RestartSec explicitly */
    unsigned timeout_start_sec;
    unsigned timeout_stop_sec;
    unsigned start_limit_burst;
    unsigned start_limit_interval_sec;

    char requires[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t requires_count;
    char wants[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t wants_count;
    char after[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t after_count;
    char before[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t before_count;
    char conflicts[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t conflicts_count;
} nx_unit;

typedef struct {
    int line;
    char message[256];
} nx_unit_diag;

void nx_unit_init(nx_unit *unit);
const char *nx_restart_policy_name(nx_restart_policy policy);
const char *nx_unit_kind_name(nx_unit_kind kind);
const char *nx_unit_ready_name(nx_unit_ready ready);

/* Parse one unit file. Name defaults to the file stem; [Unit] Description is
 * optional. Diagnostics carry the failing line. */
nx_error nx_unit_parse_file(const char *path, nx_unit *unit, nx_unit_diag *diag);

/* Load every *.service file in `dir`. Errors identify the offending file in
 * diag->message. */
nx_error nx_unit_load_dir(const char *dir, nx_unit *units, size_t cap, size_t *count,
                          nx_unit_diag *diag);

const char *nx_unit_diag_message(const nx_unit_diag *diag);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CONFIG_UNIT_H */
