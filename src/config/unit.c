#define _POSIX_C_SOURCE 200809L

#include "nexora/config/unit.h"
#include "nexora/config/unit_syntax.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nexora/common/io.h"

#define NX_UNIT_TEXT_MAX 32768

typedef enum { SECTION_NONE = 0, SECTION_UNIT, SECTION_SERVICE, SECTION_LIFECYCLE } section_kind;

#include "unit-internal.h"

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    size_t n = strlen(message);

    diag->line = line;
    if (n >= sizeof(diag->message)) {
        n = sizeof(diag->message) - 1;
    }
    memcpy(diag->message, message, n);
    diag->message[n] = '\0';
}

const char *nx_unit_diag_message(const nx_unit_diag *diag)
{
    return diag == NULL ? "" : diag->message;
}

void nx_unit_init(nx_unit *unit)
{
    if (unit == NULL) {
        return;
    }
    memset(unit, 0, sizeof(*unit));
    unit->kind = NX_UNIT_KIND_PROCESS;
    unit->ready = NX_UNIT_READY_EXEC;
    unit->restart = NX_RESTART_NO;
    unit->restart_sec = 1;
    unit->timeout_start_sec = 10;
    unit->timeout_stop_sec = 5;
    unit->start_limit_burst = 5;
    unit->start_limit_interval_sec = 10;
}

const char *nx_unit_kind_name(nx_unit_kind kind)
{
    switch (kind) {
    case NX_UNIT_KIND_PROCESS:
        return "process";
    case NX_UNIT_KIND_SCRIPTED:
        return "scripted";
    case NX_UNIT_KIND_INTERNAL:
        return "internal";
    case NX_UNIT_KIND_GROUP:
        return "group";
    default:
        return "unknown";
    }
}

const char *nx_unit_ready_name(nx_unit_ready ready)
{
    switch (ready) {
    case NX_UNIT_READY_EXEC:
        return "exec";
    case NX_UNIT_READY_EXIT:
        return "exit";
    case NX_UNIT_READY_IMMEDIATE:
        return "immediate";
    default:
        return "unknown";
    }
}

const char *nx_restart_policy_name(nx_restart_policy policy)
{
    switch (policy) {
    case NX_RESTART_NO:
        return "no";
    case NX_RESTART_ON_FAILURE:
        return "on-failure";
    case NX_RESTART_ALWAYS:
        return "always";
    default:
        return "unknown";
    }
}

static bool valid_name(const char *s)
{
    return nx_unit_stem_valid(s);
}

/* A service dependency must name a .service unit. An omitted suffix means
 * .service (the systemd convention), and an explicit .service suffix is
 * normalized away so the graph has one spelling. Socket and Timer units are
 * not services: requiring one cannot start it through this manager and would
 * make `nx verify` accept a configuration the runtime rejects. */
static bool normalize_dependency(const char *token, char *out, size_t cap, int line,
                                 nx_unit_diag *diag)
{
    size_t n = strlen(token);
    size_t cut = 0;

    if (n > 8 && strcmp(token + n - 8, ".service") == 0) {
        cut = 8;
    } else if (n > 7 && strcmp(token + n - 7, ".socket") == 0) {
        diag_set(diag, line,
                 "service dependencies cannot name socket units; link the socket to its "
                 "service with Service=");
        return false;
    } else if (n > 6 && strcmp(token + n - 6, ".timer") == 0) {
        diag_set(diag, line,
                 "service dependencies cannot name timer units; link the timer to its "
                 "service with Unit=");
        return false;
    }
    n -= cut;
    if (n >= cap || n == 0) {
        diag_set(diag, line, "invalid unit name in dependency list");
        return false;
    }
    memcpy(out, token, n);
    out[n] = '\0';
    return true;
}

static nx_error append_dep(char (*list)[NX_UNIT_NAME_MAX], size_t *count, const char *value,
                           const char *key, int line, nx_unit_diag *diag)
{
    char work[256];
    char *save = NULL;
    char *tok;

    if (strlen(value) >= sizeof(work)) {
        diag_set(diag, line, "dependency list too long");
        return NX_ERR_PARSE;
    }
    (void)snprintf(work, sizeof(work), "%s", value);
    for (tok = strtok_r(work, " \t", &save); tok != NULL; tok = strtok_r(NULL, " \t", &save)) {
        char normalized[NX_UNIT_NAME_MAX];
        size_t i;

        if (!valid_name(tok) ||
            !normalize_dependency(tok, normalized, sizeof(normalized), line, diag)) {
            return NX_ERR_PARSE;
        }
        if (*count >= NX_UNIT_DEPS_MAX) {
            diag_set(diag, line, "too many dependencies (limit 8 per directive)");
            return NX_ERR_PARSE;
        }
        for (i = 0; i < *count; i++) {
            if (strcmp(list[i], normalized) == 0) {
                diag_set(diag, line, "duplicate dependency entry");
                return NX_ERR_PARSE;
            }
        }
        (void)snprintf(list[*count], NX_UNIT_NAME_MAX, "%s", normalized);
        (*count)++;
    }
    (void)key;
    return NX_OK;
}

static nx_error handle_unit_key(const char *key, const char *value, int line, nx_unit *unit,
                                seen_flags *seen, nx_unit_diag *diag)
{
    if (strcmp(key, "Description") == 0) {
        if (seen->description) {
            diag_set(diag, line, "duplicate Description");
            return NX_ERR_PARSE;
        }
        if (value[0] == '\0' || strlen(value) >= NX_UNIT_DESC_MAX) {
            diag_set(diag, line, "invalid Description");
            return NX_ERR_PARSE;
        }
        seen->description = true;
        (void)snprintf(unit->description, sizeof(unit->description), "%s", value);
        return NX_OK;
    }
    if (strcmp(key, "Requires") == 0) {
        return append_dep(unit->requires, &unit->requires_count, value, key, line, diag);
    }
    if (strcmp(key, "Wants") == 0) {
        return append_dep(unit->wants, &unit->wants_count, value, key, line, diag);
    }
    if (strcmp(key, "After") == 0) {
        return append_dep(unit->after, &unit->after_count, value, key, line, diag);
    }
    if (strcmp(key, "Before") == 0) {
        return append_dep(unit->before, &unit->before_count, value, key, line, diag);
    }
    if (strcmp(key, "Conflicts") == 0) {
        return append_dep(unit->conflicts, &unit->conflicts_count, value, key, line, diag);
    }
    {
        char msg[160];
        (void)snprintf(msg, sizeof(msg), "unsupported [Unit] directive '%s'", key);
        diag_set(diag, line, msg);
    }
    return NX_ERR_PARSE;
}

static nx_error parse_text(char *text, const char *source, nx_unit *unit, nx_unit_diag *diag)
{
    nx_syntax_reader reader;
    nx_syntax_entry entry;
    section_kind section = SECTION_NONE;
    seen_flags seen;
    bool has_entry = false;

    (void)source;
    memset(&seen, 0, sizeof(seen));
    nx_syntax_reader_init(&reader, text, strlen(text));
    while (nx_syntax_next(&reader, &entry, &has_entry, diag) == NX_OK && has_entry) {
        if (entry.kind == NX_SYNTAX_SECTION) {
            if (strcmp(entry.section, "Unit") == 0) {
                section = SECTION_UNIT;
            } else if (strcmp(entry.section, "Service") == 0) {
                section = SECTION_SERVICE;
            } else if (strcmp(entry.section, "Lifecycle") == 0) {
                section = SECTION_LIFECYCLE;
            } else {
                diag_set(diag, entry.line,
                         "unsupported section (supported: [Unit], [Service], [Lifecycle])");
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (section == SECTION_UNIT) {
            if (handle_unit_key(entry.key, entry.value, entry.line, unit, &seen, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (section == SECTION_SERVICE) {
            if (nx_unit_handle_service_key(entry.key, entry.value, entry.line, unit, &seen,
                                           diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (section == SECTION_LIFECYCLE) {
            if (nx_unit_handle_lifecycle_key(entry.key, entry.value, entry.line, unit, &seen,
                                             diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        }
    }
    if (diag != NULL && diag->message[0] != '\0') {
        return NX_ERR_PARSE;
    }
    if (unit->kind == NX_UNIT_KIND_INTERNAL || unit->kind == NX_UNIT_KIND_GROUP) {
        if (unit->exec_start[0] != '\0' || unit->has_exec_stop || unit->has_exec_reload) {
            diag_set(diag, 0, "internal/group units cannot declare ExecStart/ExecStop/ExecReload");
            return NX_ERR_PARSE;
        }
        if (unit->restart != NX_RESTART_NO) {
            diag_set(diag, 0, "internal/group units cannot use Restart=");
            return NX_ERR_PARSE;
        }
    } else if (unit->exec_start[0] == '\0') {
        diag_set(diag, 0, "missing required ExecStart");
        return NX_ERR_PARSE;
    }
    if (unit->kind != NX_UNIT_KIND_PROCESS) {
        if (unit->run_in_cgroup[0] != '\0') {
            diag_set(diag, 0, "RunInCgroup is only valid for Kind=process");
            return NX_ERR_PARSE;
        }
        if (unit->restart != NX_RESTART_NO) {
            diag_set(diag, 0, "Restart= is only valid for Kind=process");
            return NX_ERR_PARSE;
        }
    }
    if ((unit->ready == NX_UNIT_READY_EXEC) != (unit->kind == NX_UNIT_KIND_PROCESS) ||
        (unit->ready == NX_UNIT_READY_EXIT) != (unit->kind == NX_UNIT_KIND_SCRIPTED) ||
        (unit->ready == NX_UNIT_READY_IMMEDIATE) !=
            (unit->kind == NX_UNIT_KIND_INTERNAL || unit->kind == NX_UNIT_KIND_GROUP)) {
        char msg[160];
        (void)snprintf(msg, sizeof(msg), "Ready=%s is not valid for Kind=%s",
                       nx_unit_ready_name(unit->ready), nx_unit_kind_name(unit->kind));
        diag_set(diag, 0, msg);
        return NX_ERR_PARSE;
    }
    if (strchr(unit->name, '@') != NULL && unit->kind != NX_UNIT_KIND_PROCESS) {
        diag_set(diag, 0, "Accept=yes handler templates must use Kind=process");
        return NX_ERR_PARSE;
    }
    (void)source;
    return NX_OK;
}

static void name_from_path(const char *path, char *name, size_t cap)
{
    const char *base = strrchr(path, '/');
    size_t len;

    base = base == NULL ? path : base + 1;
    len = strlen(base);
    if (len > 8 && strcmp(base + len - 8, ".service") == 0) {
        len -= 8;
    }
    if (len >= cap) {
        len = cap - 1;
    }
    memcpy(name, base, len);
    name[len] = '\0';
}

nx_error nx_unit_parse_file(const char *path, nx_unit *unit, nx_unit_diag *diag)
{
    char text[NX_UNIT_TEXT_MAX];
    size_t len = 0;
    nx_error err;
    char name[NX_UNIT_NAME_MAX];

    if (diag != NULL) {
        diag->line = 0;
        diag->message[0] = '\0';
    }
    if (path == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    name_from_path(path, name, sizeof(name));
    if (!valid_name(name)) {
        diag_set(diag, 0, "invalid unit file name");
        return NX_ERR_PARSE;
    }
    err = nx_io_read_file(NULL, path, text, sizeof(text), &len);
    if (err != NX_OK) {
        diag_set(diag, 0, "cannot read unit file");
        return err;
    }
    if (len == 0) {
        diag_set(diag, 0, "empty unit file");
        return NX_ERR_PARSE;
    }
    nx_unit_init(unit);
    (void)snprintf(unit->name, sizeof(unit->name), "%s", name);
    return parse_text(text, path, unit, diag);
}

nx_error nx_unit_load_dir(const char *dir, nx_unit *units, size_t cap, size_t *count,
                          nx_unit_diag *diag)
{
    DIR *d;
    struct dirent *ent;
    char path[NX_PATH_MAX];

    if (dir == NULL || units == NULL || count == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    d = opendir(dir);
    if (d == NULL) {
        diag_set(diag, 0, "cannot open unit directory");
        return NX_ERR_IO;
    }
    while ((ent = readdir(d)) != NULL) {
        size_t n = strlen(ent->d_name);
        size_t i;

        if (n <= 8 || strcmp(ent->d_name + n - 8, ".service") != 0) {
            continue;
        }
        if (*count >= cap) {
            closedir(d);
            diag_set(diag, 0, "too many unit files (limit 32)");
            return NX_ERR_PARSE;
        }
        (void)snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (nx_unit_parse_file(path, &units[*count], diag) != NX_OK) {
            char msg[300];
            int line = diag == NULL ? 0 : diag->line;
            (void)snprintf(msg, sizeof(msg), "%s: %s", ent->d_name, nx_unit_diag_message(diag));
            diag_set(diag, line, msg);
            closedir(d);
            return NX_ERR_PARSE;
        }
        for (i = 0; i < *count; i++) {
            if (strcmp(units[i].name, units[*count].name) == 0) {
                closedir(d);
                diag_set(diag, 0, "duplicate unit name");
                return NX_ERR_PARSE;
            }
        }
        (*count)++;
    }
    closedir(d);
    return NX_OK;
}
