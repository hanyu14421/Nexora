#define _POSIX_C_SOURCE 200809L

#include "unit-internal.h"
#include "nexora/config/unit_syntax.h"
#include "nexora/config/env_expand.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    size_t n;
    if (diag == NULL) {
        return;
    }
    n = strlen(message);
    diag->line = line;
    if (n >= sizeof(diag->message)) {
        n = sizeof(diag->message) - 1;
    }
    memcpy(diag->message, message, n);
    diag->message[n] = '\0';
}

/* A RunInCgroup value is a cgroup path, never a shell expression. Reject
 * empty components and dot-dot before the path reaches any filesystem walk. */
static bool valid_cgroup_path(const char *s)
{
    const char *p;
    bool at_start = true;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    p = s;
    if (*p == '/') {
        p++;
        if (*p == '\0') {
            return true;
        }
    }
    for (; *p != '\0'; p++) {
        if (*p == '/') {
            if (at_start) {
                return false;
            }
            at_start = true;
            continue;
        }
        if ((unsigned char)*p < 0x20u || (unsigned char)*p == 0x7fu) {
            return false;
        }
        if (at_start) {
            const char *end = p;
            size_t len;
            while (end[0] != '\0' && end[0] != '/') {
                end++;
            }
            len = (size_t)(end - p);
            if ((len == 1u && p[0] == '.') || (len == 2u && p[0] == '.' && p[1] == '.')) {
                return false;
            }
            at_start = false;
        }
    }
    return !at_start;
}

static bool parse_unsigned(const char *s, unsigned max, unsigned *out)
{
    char *end = NULL;
    unsigned long v;

    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    v = strtoul(s, &end, 10);
    if (end == NULL || *end != '\0' || v > max) {
        return false;
    }
    *out = (unsigned)v;
    return true;
}

static nx_error set_command(char *dst, size_t cap, const char *value, const char *key, int line,
                            nx_unit_diag *diag)
{
    if (value[0] == '\0') {
        diag_set(diag, line, "empty command");
        return NX_ERR_PARSE;
    }
    if (strlen(value) >= cap) {
        diag_set(diag, line, "command too long");
        return NX_ERR_PARSE;
    }
    nx_syntax_copy_value(dst, cap, value);
    (void)key;
    return NX_OK;
}

static bool valid_env_key(const char *key, size_t len)
{
    size_t i;

    if (len == 0 || (!(key[0] == '_' || isalpha((unsigned char)key[0])))) {
        return false;
    }
    for (i = 1; i < len; i++) {
        if (!(key[i] == '_' || isalnum((unsigned char)key[i]))) {
            return false;
        }
    }
    return true;
}

static nx_error add_environment(nx_unit *unit, const char *value, int line, nx_unit_diag *diag)
{
    const char *eq = strchr(value, '=');
    size_t len;

    if (eq == NULL || eq == value) {
        diag_set(diag, line, "Environment= expects KEY=VALUE");
        return NX_ERR_PARSE;
    }
    if (!valid_env_key(value, (size_t)(eq - value))) {
        diag_set(diag, line, "Environment= key must match [A-Za-z_][A-Za-z0-9_]*");
        return NX_ERR_PARSE;
    }
    if (strstr(value, "LISTEN_FDS=") == value || strstr(value, "LISTEN_FDNAMES=") == value ||
        strstr(value, "LISTEN_PID=") == value) {
        diag_set(diag, line, "Environment= cannot override activation-owned LISTEN_* variables");
        return NX_ERR_PARSE;
    }
    if (strchr(value, '"') != NULL || strchr(value, '\'') != NULL) {
        diag_set(diag, line, "Environment= quoting is not supported; use a literal KEY=VALUE");
        return NX_ERR_PARSE;
    }
    {
        char expanded[NX_UNIT_ENV_ITEM_MAX];
        char item[NX_UNIT_ENV_ITEM_MAX];
        const char *entries[NX_UNIT_ENV_MAX];
        size_t key_len = (size_t)(eq - value);
        size_t value_len;
        size_t i;

        for (i = 0; i < unit->environment_count; i++) {
            entries[i] = unit->environment[i];
        }
        if (nx_env_expand(eq + 1, expanded, sizeof(expanded), line, entries,
                          unit->environment_count, diag) != NX_OK) {
            return NX_ERR_PARSE;
        }
        value_len = strlen(expanded);
        if (key_len + 1u + value_len >= sizeof(item)) {
            diag_set(diag, line, "Environment= entry is too long after expansion");
            return NX_ERR_PARSE;
        }
        memcpy(item, value, key_len);
        item[key_len] = '=';
        memcpy(item + key_len + 1u, expanded, value_len + 1u);
        len = key_len + 1u + value_len;
        if (unit->environment_count >= NX_UNIT_ENV_MAX) {
            diag_set(diag, line, "too many Environment= entries");
            return NX_ERR_PARSE;
        }
        memcpy(unit->environment[unit->environment_count], item, len + 1);
        unit->environment_count++;
    }
    return NX_OK;
}

nx_error nx_unit_handle_service_key(const char *key, const char *value, int line, nx_unit *unit,
                                   seen_flags *seen, nx_unit_diag *diag)
{
    if (strcmp(key, "Type") == 0) {
        if (seen->type) {
            diag_set(diag, line, "duplicate Type");
            return NX_ERR_PARSE;
        }
        if (seen->kind) {
            diag_set(diag, line, "Type= conflicts with [Lifecycle] Kind=; use only Kind=");
            return NX_ERR_PARSE;
        }
        if (strcmp(value, "simple") != 0) {
            diag_set(diag, line,
                     "unsupported Type=; use [Lifecycle] Kind=process|scripted|internal|group "
                     "(systemd exec/forking/oneshot/notify are not implemented)");
            return NX_ERR_PARSE;
        }
        seen->type = true;
        unit->kind = NX_UNIT_KIND_PROCESS;
        if (!seen->ready) {
            unit->ready = NX_UNIT_READY_EXEC;
        }
        return NX_OK;
    }
    if (strcmp(key, "ExecStart") == 0) {
        if (seen->exec_start) {
            diag_set(diag, line, "duplicate ExecStart; only one command is supported");
            return NX_ERR_PARSE;
        }
        seen->exec_start = true;
        return set_command(unit->exec_start, sizeof(unit->exec_start), value, key, line, diag);
    }
    if (strcmp(key, "ExecStop") == 0) {
        if (seen->exec_stop) {
            diag_set(diag, line, "duplicate ExecStop");
            return NX_ERR_PARSE;
        }
        seen->exec_stop = true;
        unit->has_exec_stop = true;
        return set_command(unit->exec_stop, sizeof(unit->exec_stop), value, key, line, diag);
    }
    if (strcmp(key, "ExecReload") == 0) {
        if (seen->exec_reload) {
            diag_set(diag, line, "duplicate ExecReload");
            return NX_ERR_PARSE;
        }
        seen->exec_reload = true;
        unit->has_exec_reload = true;
        return set_command(unit->exec_reload, sizeof(unit->exec_reload), value, key, line, diag);
    }
    if (strcmp(key, "Environment") == 0) {
        return add_environment(unit, value, line, diag);
    }
    if (strcmp(key, "EnvironmentFile") == 0) {
        const char *path = value;
        bool optional = false;
        size_t n;

        if (unit->environment_file_count >= NX_UNIT_ENV_FILE_MAX) {
            diag_set(diag, line, "too many EnvironmentFile= entries (limit 4)");
            return NX_ERR_PARSE;
        }
        if (*path == '-') {
            optional = true;
            path++;
        }
        if (*path != '/' || strchr(path, '\n') != NULL || strchr(path, '\r') != NULL ||
            strchr(path, '"') != NULL || strchr(path, '\'') != NULL) {
            diag_set(diag, line, "EnvironmentFile= expects an absolute path");
            return NX_ERR_PARSE;
        }
        n = strlen(path);
        if (n == 0 || n >= NX_UNIT_ENV_FILE_PATH_MAX) {
            diag_set(diag, line, "EnvironmentFile= path is too long");
            return NX_ERR_PARSE;
        }
        memcpy(unit->environment_file[unit->environment_file_count], path, n + 1u);
        unit->environment_file_optional[unit->environment_file_count] = optional;
        unit->environment_file_line[unit->environment_file_count] = line;
        unit->environment_file_count++;
        return NX_OK;
    }
    if (strcmp(key, "WorkingDirectory") == 0) {
        if (seen->working_directory) {
            diag_set(diag, line, "duplicate WorkingDirectory");
            return NX_ERR_PARSE;
        }
        {
            char expanded[NX_UNIT_CWD_MAX];
            const char *entries[NX_UNIT_ENV_MAX];
            const char *path = value;
            bool optional = false;
            size_t i;
            for (i = 0; i < unit->environment_count; i++) {
                entries[i] = unit->environment[i];
            }
            if (*path == '-') {
                optional = true;
                path++;
            }
            if (nx_env_expand(path, expanded, sizeof(expanded), line, entries,
                              unit->environment_count, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
            if (expanded[0] != '/' || strchr(expanded, '\n') != NULL ||
                strchr(expanded, '\r') != NULL) {
                diag_set(diag, line,
                         "WorkingDirectory= must expand to an absolute path shorter than 256 bytes");
                return NX_ERR_PARSE;
            }
            seen->working_directory = true;
            unit->has_working_directory = true;
            unit->working_directory_optional = optional;
            nx_syntax_copy_value(unit->working_directory, sizeof(unit->working_directory),
                                 expanded);
        }
        return NX_OK;
    }
    if (strcmp(key, "Umask") == 0) {
        unsigned mask = 0;
        const char *p;
        if (seen->umask) {
            diag_set(diag, line, "duplicate Umask");
            return NX_ERR_PARSE;
        }
        if (value[0] == '\0') {
            diag_set(diag, line, "Umask= expects an octal mask in 0000..0777");
            return NX_ERR_PARSE;
        }
        for (p = value; *p != '\0'; p++) {
            unsigned digit;
            if (*p < '0' || *p > '7') {
                diag_set(diag, line, "Umask= expects an octal mask in 0000..0777");
                return NX_ERR_PARSE;
            }
            digit = (unsigned)(*p - '0');
            /* Check before multiplying so an overlong value cannot wrap back
             * into the accepted range. */
            if (mask > (0777u - digit) / 8u) {
                diag_set(diag, line, "Umask= expects an octal mask in 0000..0777");
                return NX_ERR_PARSE;
            }
            mask = mask * 8u + digit;
        }
        seen->umask = true;
        unit->has_umask = true;
        unit->umask = mask;
        return NX_OK;
    }
    if (strcmp(key, "RunInCgroup") == 0) {
        if (seen->run_in_cgroup) {
            diag_set(diag, line, "duplicate RunInCgroup");
            return NX_ERR_PARSE;
        }
        if (value[0] == '\0' || strlen(value) >= NX_UNIT_CGROUP_MAX ||
            !valid_cgroup_path(value)) {
            diag_set(diag, line, "invalid RunInCgroup");
            return NX_ERR_PARSE;
        }
        seen->run_in_cgroup = true;
        nx_syntax_copy_value(unit->run_in_cgroup, sizeof(unit->run_in_cgroup), value);
        return NX_OK;
    }
    if (strcmp(key, "Restart") == 0) {
        if (seen->restart) {
            diag_set(diag, line, "duplicate Restart");
            return NX_ERR_PARSE;
        }
        seen->restart = true;
        if (strcmp(value, "no") == 0) {
            unit->restart = NX_RESTART_NO;
        } else if (strcmp(value, "on-failure") == 0) {
            unit->restart = NX_RESTART_ON_FAILURE;
        } else if (strcmp(value, "always") == 0) {
            unit->restart = NX_RESTART_ALWAYS;
        } else {
            diag_set(diag, line, "unsupported Restart= value (no|on-failure|always)");
            return NX_ERR_PARSE;
        }
        return NX_OK;
    }
    if (strcmp(key, "RestartSec") == 0 || strcmp(key, "TimeoutStartSec") == 0 ||
        strcmp(key, "TimeoutStopSec") == 0 || strcmp(key, "StartLimitBurst") == 0 ||
        strcmp(key, "StartLimitIntervalSec") == 0) {
        unsigned v = 0;
        unsigned *slot = NULL;
        bool *flag = NULL;

        if (strcmp(key, "RestartSec") == 0) {
            slot = &unit->restart_sec;
            flag = &seen->restart_sec;
        } else if (strcmp(key, "TimeoutStartSec") == 0) {
            slot = &unit->timeout_start_sec;
            flag = &seen->timeout_start_sec;
        } else if (strcmp(key, "TimeoutStopSec") == 0) {
            slot = &unit->timeout_stop_sec;
            flag = &seen->timeout_stop_sec;
        } else if (strcmp(key, "StartLimitBurst") == 0) {
            slot = &unit->start_limit_burst;
            flag = &seen->start_limit_burst;
        } else {
            slot = &unit->start_limit_interval_sec;
            flag = &seen->start_limit_interval_sec;
        }
        if (*flag) {
            diag_set(diag, line, "duplicate time/counter directive");
            return NX_ERR_PARSE;
        }
        if (!parse_unsigned(value, 86400u, &v)) {
            diag_set(diag, line, "expected non-negative integer (seconds/count)");
            return NX_ERR_PARSE;
        }
        *flag = true;
        *slot = v;
        if (strcmp(key, "RestartSec") == 0) {
            /* Semantic checks must distinguish "set to the default" from
             * "not set": a warning applies only to the explicit form. */
            unit->has_restart_sec = true;
        }
        return NX_OK;
    }
    {
        char msg[160];
        (void)snprintf(msg, sizeof(msg), "unsupported [Service] directive '%s'", key);
        diag_set(diag, line, msg);
    }
    return NX_ERR_PARSE;
}

/* Nexora-native lifecycle section. Kind determines readiness and post-start
 * ownership; Ready is accepted only when it agrees with Kind. */
nx_error nx_unit_handle_lifecycle_key(const char *key, const char *value, int line, nx_unit *unit,
                                      seen_flags *seen, nx_unit_diag *diag)
{
    if (strcmp(key, "Kind") == 0) {
        if (seen->kind) {
            diag_set(diag, line, "duplicate [Lifecycle] Kind");
            return NX_ERR_PARSE;
        }
        if (seen->type) {
            diag_set(diag, line, "[Lifecycle] Kind= conflicts with [Service] Type=");
            return NX_ERR_PARSE;
        }
        seen->kind = true;
        if (strcmp(value, "process") == 0) {
            unit->kind = NX_UNIT_KIND_PROCESS;
            if (!seen->ready) {
                unit->ready = NX_UNIT_READY_EXEC;
            }
        } else if (strcmp(value, "scripted") == 0) {
            unit->kind = NX_UNIT_KIND_SCRIPTED;
            if (!seen->ready) {
                unit->ready = NX_UNIT_READY_EXIT;
            }
        } else if (strcmp(value, "internal") == 0) {
            unit->kind = NX_UNIT_KIND_INTERNAL;
            if (!seen->ready) {
                unit->ready = NX_UNIT_READY_IMMEDIATE;
            }
        } else if (strcmp(value, "group") == 0) {
            unit->kind = NX_UNIT_KIND_GROUP;
            if (!seen->ready) {
                unit->ready = NX_UNIT_READY_IMMEDIATE;
            }
        } else {
            diag_set(diag, line, "Kind= must be process, scripted, internal or group");
            return NX_ERR_PARSE;
        }
        return NX_OK;
    }
    if (strcmp(key, "Ready") == 0) {
        if (seen->ready) {
            diag_set(diag, line, "duplicate [Lifecycle] Ready");
            return NX_ERR_PARSE;
        }
        seen->ready = true;
        if (strcmp(value, "exec") == 0) {
            unit->ready = NX_UNIT_READY_EXEC;
        } else if (strcmp(value, "exit") == 0) {
            unit->ready = NX_UNIT_READY_EXIT;
        } else if (strcmp(value, "immediate") == 0) {
            unit->ready = NX_UNIT_READY_IMMEDIATE;
        } else {
            diag_set(diag, line, "Ready= must be exec, exit or immediate");
            return NX_ERR_PARSE;
        }
        return NX_OK;
    }
    {
        char msg[160];
        (void)snprintf(msg, sizeof(msg), "unsupported [Lifecycle] directive '%s'", key);
        diag_set(diag, line, msg);
    }
    return NX_ERR_PARSE;
}
