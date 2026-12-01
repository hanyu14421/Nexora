#define _POSIX_C_SOURCE 200809L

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
    diag->line = line;
    n = strlen(message);
    if (n >= sizeof(diag->message)) {
        n = sizeof(diag->message) - 1u;
    }
    memcpy(diag->message, message, n);
    diag->message[n] = '\0';
}

static bool valid_name(const char *name, size_t len)
{
    size_t i;

    if (len == 0 || !(isalpha((unsigned char)name[0]) || name[0] == '_')) {
        return false;
    }
    for (i = 1; i < len; i++) {
        if (!(isalnum((unsigned char)name[i]) || name[i] == '_')) {
            return false;
        }
    }
    return true;
}

typedef enum {
    LOOKUP_FOUND = 0,
    LOOKUP_MISSING,
    LOOKUP_NOMEM
} lookup_result;

/* Later definitions win, matching sequential setenv() in the child. */
static lookup_result lookup(const char *name, size_t len, const char *const *entries,
                            size_t entry_count, const char **value)
{
    size_t i;

    for (i = entry_count; i > 0; i--) {
        const char *entry = entries[i - 1];
        const char *eq;

        if (entry == NULL) {
            continue;
        }
        eq = strchr(entry, '=');
        if (eq == NULL || (size_t)(eq - entry) != len || strncmp(entry, name, len) != 0) {
            continue;
        }
        *value = eq + 1;
        return LOOKUP_FOUND;
    }
    if (len == 4 && strncmp(name, "PATH", 4) == 0) {
        *value = NX_DEFAULT_PATH;
        return LOOKUP_FOUND;
    }
    {
        char *key = malloc(len + 1u);
        const char *found;

        if (key == NULL) {
            return LOOKUP_NOMEM;
        }
        memcpy(key, name, len);
        key[len] = '\0';
        found = getenv(key);
        free(key);
        *value = found;
        return found == NULL ? LOOKUP_MISSING : LOOKUP_FOUND;
    }
}

static bool append(char **out, char *dst, size_t cap, const char *text, size_t len)
{
    if (*out - dst + (ptrdiff_t)len >= (ptrdiff_t)cap) {
        return false;
    }
    memcpy(*out, text, len);
    *out += len;
    return true;
}

nx_error nx_env_expand(const char *input, char *out, size_t cap, int line,
                       const char *const *entries, size_t entry_count, nx_unit_diag *diag)
{
    const char *p;
    char *w;
    char *end;

    if (input == NULL || out == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (entries == NULL && entry_count != 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    w = out;
    end = out + cap - 1u;
    for (p = input; *p != '\0'; p++) {
        const char *name;
        size_t name_len;
        const char *value = NULL;
        const char *def = NULL;
        lookup_result lookup_rc;
        size_t def_len = 0;
        bool braced = false;

        if (*p != '$') {
            if (w >= end) {
                diag_set(diag, line, "expanded environment value is too long");
                return NX_ERR_PARSE;
            }
            *w++ = *p;
            continue;
        }
        if (p[1] == '$') {
            if (w >= end) {
                diag_set(diag, line, "expanded environment value is too long");
                return NX_ERR_PARSE;
            }
            *w++ = '$';
            p++;
            continue;
        }
        if (p[1] == '{') {
            const char *close;
            const char *colon;

            braced = true;
            name = p + 2;
            close = strchr(name, '}');
            if (close == NULL) {
                diag_set(diag, line, "unterminated ${...} in environment value");
                return NX_ERR_PARSE;
            }
            colon = memchr(name, ':', (size_t)(close - name));
            if (colon != NULL) {
                if (colon[1] != '-' || colon + 2 > close) {
                    diag_set(diag, line, "unsupported ${...} form (only ${NAME} or ${NAME:-default})");
                    return NX_ERR_PARSE;
                }
                name_len = (size_t)(colon - name);
                def = colon + 2;
                def_len = (size_t)(close - def);
                p = close;
            } else {
                name_len = (size_t)(close - name);
                p = close;
            }
        } else {
            name = p + 1;
            name_len = 0;
            while (name[name_len] != '\0' &&
                   (isalnum((unsigned char)name[name_len]) || name[name_len] == '_')) {
                name_len++;
            }
            if (name_len == 0) {
                if (w >= end) {
                    diag_set(diag, line, "expanded environment value is too long");
                    return NX_ERR_PARSE;
                }
                *w++ = '$';
                continue;
            }
            p = name + name_len - 1;
        }
        if (!valid_name(name, name_len)) {
            diag_set(diag, line, "invalid environment variable name");
            return NX_ERR_PARSE;
        }
        lookup_rc = lookup(name, name_len, entries, entry_count, &value);
        if (lookup_rc == LOOKUP_NOMEM) {
            diag_set(diag, line, "out of memory expanding environment value");
            return NX_ERR_INTERNAL;
        }
        if (lookup_rc == LOOKUP_MISSING || (braced && def != NULL && value[0] == '\0')) {
            if (def != NULL) {
                value = def;
                if (!append(&w, out, cap, value, def_len)) {
                    diag_set(diag, line, "expanded environment value is too long");
                    return NX_ERR_PARSE;
                }
                continue;
            }
            {
                char msg[192];
                (void)snprintf(msg, sizeof(msg),
                               "undefined environment variable '%.*s' (use ${%.*s:-default} "
                               "for an optional value)", (int)name_len, name, (int)name_len,
                               name);
                diag_set(diag, line, msg);
            }
            return NX_ERR_PARSE;
        }
        if (!append(&w, out, cap, value, strlen(value))) {
            diag_set(diag, line, "expanded environment value is too long");
            return NX_ERR_PARSE;
        }
    }
    *w = '\0';
    return NX_OK;
}
