#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/config/unit_syntax.h"
#include "socket-config-internal.h"

#include <stdio.h>
#include <string.h>

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = line;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
}

static nx_error append_dependency(char (*list)[NX_UNIT_NAME_MAX], size_t *count,
                                   const char *value, const char *key, int line,
                                   nx_unit_diag *diag)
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
        /* Bare dependencies mean .service; explicit .socket/.timer/.target
         * names keep their suffix because prepared nodes use full names. */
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

nx_error nx_socket_parse_unit_directive(nx_socket_unit *unit, const char *key,
                                        const char *value, int line, bool *described,
                                        nx_unit_diag *diag)
{
    if (strcmp(key, "Description") == 0) {
        if (*described || value[0] == '\0' || strlen(value) >= sizeof(unit->description)) {
            diag_set(diag, line, "invalid or duplicate Description");
            return NX_ERR_PARSE;
        }
        *described = true;
        nx_syntax_copy_value(unit->description, sizeof(unit->description), value);
    } else if (strcmp(key, "Requires") == 0) {
        return append_dependency(unit->requires, &unit->requires_count, value, key, line,
                                 diag);
    } else if (strcmp(key, "Wants") == 0) {
        return append_dependency(unit->wants, &unit->wants_count, value, key, line, diag);
    } else if (strcmp(key, "After") == 0) {
        return append_dependency(unit->after, &unit->after_count, value, key, line, diag);
    } else if (strcmp(key, "Before") == 0) {
        return append_dependency(unit->before, &unit->before_count, value, key, line, diag);
    } else if (strcmp(key, "Conflicts") == 0) {
        return append_dependency(unit->conflicts, &unit->conflicts_count, value, key, line,
                                 diag);
    } else {
        char msg[160];
        (void)snprintf(msg, sizeof(msg), "unsupported [Unit] directive '%s'", key);
        diag_set(diag, line, msg);
        return NX_ERR_PARSE;
    }
    return NX_OK;
}
