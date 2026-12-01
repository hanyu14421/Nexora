#define _POSIX_C_SOURCE 200809L

#include "nexora/service/target.h"
#include "nexora/config/unit_syntax.h"
#include "nexora/common/io.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#define NX_TARGET_TEXT_MAX 32768

typedef enum { SECTION_NONE = 0, SECTION_UNIT, SECTION_TARGET, SECTION_INSTALL } section_kind;

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = line;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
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
    nx_syntax_copy_value(work, sizeof(work), value);
    for (tok = strtok_r(work, " \t", &save); tok != NULL;
         tok = strtok_r(NULL, " \t", &save)) {
        char normalized[NX_UNIT_NAME_MAX];
        size_t n = strlen(tok);
        size_t i;

        if (!nx_unit_stem_valid(tok)) {
            diag_set(diag, line, "invalid dependency name");
            return NX_ERR_PARSE;
        }
        if (n > 8 && strcmp(tok + n - 8, ".service") == 0) {
            n -= 8;
        }
        if (n == 0 || n >= sizeof(normalized)) {
            diag_set(diag, line, "invalid dependency name length");
            return NX_ERR_PARSE;
        }
        memcpy(normalized, tok, n);
        normalized[n] = '\0';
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

static nx_error parse_text(char *text, size_t len, nx_unit *unit, nx_unit_diag *diag)
{
    nx_syntax_reader reader;
    nx_syntax_entry entry;
    section_kind section = SECTION_NONE;
    bool has_entry = false;
    bool described = false;
    nx_error syntax_err;
    nx_syntax_reader_init(&reader, text, len);
    while ((syntax_err = nx_syntax_next(&reader, &entry, &has_entry, diag)) == NX_OK &&
           has_entry) {
        if (entry.kind == NX_SYNTAX_SECTION) {
            if (strcmp(entry.section, "Unit") == 0) {
                section = SECTION_UNIT;
            } else if (strcmp(entry.section, "Target") == 0) {
                section = SECTION_TARGET;
            } else if (strcmp(entry.section, "Install") == 0) {
                section = SECTION_INSTALL;
            } else {
                diag_set(diag, entry.line,
                         "unsupported section (supported: [Unit], [Target], [Install])");
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (section == SECTION_TARGET) {
            diag_set(diag, entry.line, "[Target] directives are not supported");
            return NX_ERR_PARSE;
        }
        if (section == SECTION_INSTALL) {
            /* WantedBy/RequiredBy describe enablement, which Nexora does not
             * implement yet. They are accepted so ordinary target files load;
             * no links are created from them. */
            if (strcmp(entry.key, "WantedBy") != 0 && strcmp(entry.key, "RequiredBy") != 0) {
                diag_set(diag, entry.line, "unsupported [Install] directive");
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (strcmp(entry.key, "Description") == 0) {
            if (described || entry.value[0] == '\0' ||
                strlen(entry.value) >= sizeof(unit->description)) {
                diag_set(diag, entry.line, "invalid or duplicate Description");
                return NX_ERR_PARSE;
            }
            described = true;
            nx_syntax_copy_value(unit->description, sizeof(unit->description), entry.value);
        } else if (strcmp(entry.key, "Requires") == 0) {
            if (append_dep(unit->requires, &unit->requires_count, entry.value, entry.key,
                           entry.line, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(entry.key, "Wants") == 0) {
            if (append_dep(unit->wants, &unit->wants_count, entry.value, entry.key,
                           entry.line, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(entry.key, "After") == 0) {
            if (append_dep(unit->after, &unit->after_count, entry.value, entry.key,
                           entry.line, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(entry.key, "Before") == 0) {
            if (append_dep(unit->before, &unit->before_count, entry.value, entry.key,
                           entry.line, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(entry.key, "Conflicts") == 0) {
            if (append_dep(unit->conflicts, &unit->conflicts_count, entry.value, entry.key,
                           entry.line, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else {
            diag_set(diag, entry.line, "unsupported [Unit] directive");
            return NX_ERR_PARSE;
        }
    }
    if (syntax_err != NX_OK) {
        return syntax_err;
    }
    return NX_OK;
}

nx_error nx_target_parse_file(const char *path, nx_unit *unit, nx_unit_diag *diag)
{
    char text[NX_TARGET_TEXT_MAX];
    size_t len = 0;
    nx_error err;
    const char *base;
    size_t base_len;

    if (diag != NULL) {
        diag->line = 0;
        diag->message[0] = '\0';
    }
    if (path == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    base = strrchr(path, '/');
    base = base == NULL ? path : base + 1;
    base_len = strlen(base);
    if (base_len <= 7 || strcmp(base + base_len - 7, ".target") != 0) {
        diag_set(diag, 0, "target file name must end in .target");
        return NX_ERR_PARSE;
    }
    err = nx_io_read_file(NULL, path, text, sizeof(text), &len);
    if (err != NX_OK) {
        diag_set(diag, 0, "cannot read target file");
        return err;
    }
    if (len == 0) {
        diag_set(diag, 0, "empty target file");
        return NX_ERR_PARSE;
    }
    nx_unit_init(unit);
    unit->kind = NX_UNIT_KIND_GROUP;
    unit->ready = NX_UNIT_READY_IMMEDIATE;
    if (base_len - 7 >= sizeof(unit->name)) {
        diag_set(diag, 0, "target name too long");
        return NX_ERR_PARSE;
    }
    memcpy(unit->name, base, base_len);
    unit->name[base_len] = '\0';
    if (!nx_unit_stem_valid(unit->name)) {
        diag_set(diag, 0, "invalid target file name");
        return NX_ERR_PARSE;
    }
    return parse_text(text, len, unit, diag);
}

nx_error nx_target_load_dir(const char *dir, nx_unit *units, size_t cap, size_t *count,
                            nx_unit_diag *diag)
{
    DIR *d;
    struct dirent *ent;
    char path[NX_UNIT_NAME_MAX + 320];

    if (dir == NULL || units == NULL || count == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    d = opendir(dir);
    if (d == NULL) {
        diag_set(diag, 0, "cannot open target directory");
        return NX_ERR_IO;
    }
    while ((ent = readdir(d)) != NULL) {
        size_t n = strlen(ent->d_name);
        size_t i;

        if (n <= 7 || strcmp(ent->d_name + n - 7, ".target") != 0) {
            continue;
        }
        if (*count >= cap) {
            closedir(d);
            diag_set(diag, 0, "too many target units");
            return NX_ERR_PARSE;
        }
        (void)snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (nx_target_parse_file(path, &units[*count], diag) != NX_OK) {
            char msg[400];
            int line = diag == NULL ? 0 : diag->line;
            (void)snprintf(msg, sizeof(msg), "%s: %s", ent->d_name,
                           nx_unit_diag_message(diag));
            diag_set(diag, line, msg);
            closedir(d);
            return NX_ERR_PARSE;
        }
        for (i = 0; i < *count; i++) {
            if (strcmp(units[i].name, units[*count].name) == 0) {
                closedir(d);
                diag_set(diag, 0, "duplicate target unit name");
                return NX_ERR_PARSE;
            }
        }
        (*count)++;
    }
    closedir(d);
    return NX_OK;
}
