#define _POSIX_C_SOURCE 200809L

#include "nexora/service/exec-prefix.h"

#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

static bool is_prefix(char c)
{
    return c == '@' || c == ':' || c == '+' || c == '!';
}

static nx_error parse_prefixes(const char *command, nx_exec_command *out,
                               const char **body)
{
    const char *p = command;

    while (is_prefix(*p)) {
        char c = *p++;

        if (c == '@') {
            if (out->has_custom_argv0) {
                return NX_ERR_PARSE;
            }
            out->has_custom_argv0 = true;
        } else if (c == ':') {
            if (out->no_env_substitution) {
                return NX_ERR_PARSE;
            }
            out->no_env_substitution = true;
        } else if (c == '+' || c == '!') {
            if (out->full_privileges || out->credentials_only) {
                return NX_ERR_PARSE;
            }
            if (c == '+') {
                out->full_privileges = true;
            } else {
                out->credentials_only = true;
                if (*p == '!') {
                    p++; /* '!!' has the same credential-only effect here. */
                }
            }
        }
    }
    *body = p;
    return *p == '\0' ? NX_ERR_PARSE : NX_OK;
}

/* Split one systemd-like word list into argv. Quotes and backslash escapes
 * are honored; shell operators are deliberately not interpreted. */
static bool tokenize(const char *body, nx_exec_command *out)
{
    const char *p = body;
    char *w = out->text;
    char *end = out->text + sizeof(out->text) - 1;

    out->argc = 0;
    while (*p != '\0') {
        char *token;
        bool single = false;
        bool double_quote = false;

        while (isspace((unsigned char)*p)) {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        if (out->argc >= NX_EXEC_ARGV_MAX) {
            return false;
        }
        token = w;
        while (*p != '\0') {
            char c = *p;

            if (single) {
                if (c == '\'') {
                    single = false;
                    p++;
                } else {
                    if (w >= end) {
                        return false;
                    }
                    *w++ = *p++;
                }
                continue;
            }
            if (double_quote) {
                if (c == '"') {
                    double_quote = false;
                    p++;
                } else if (c == '\\' && p[1] != '\0') {
                    if (w >= end) {
                        return false;
                    }
                    p++;
                    *w++ = *p++;
                } else {
                    if (w >= end) {
                        return false;
                    }
                    *w++ = *p++;
                }
                continue;
            }
            if (isspace((unsigned char)c)) {
                break;
            }
            if (c == '\'') {
                single = true;
                p++;
            } else if (c == '"') {
                double_quote = true;
                p++;
            } else if (c == '\\' && p[1] != '\0') {
                if (w >= end) {
                    return false;
                }
                p++;
                *w++ = *p++;
            } else {
                if (w >= end) {
                    return false;
                }
                *w++ = *p++;
            }
        }
        if (single || double_quote || w >= end) {
            return false;
        }
        *w++ = '\0';
        out->argv[out->argc++] = token;
    }
    out->argv[out->argc] = NULL;
    return true;
}

static bool has_shell_metachar(const char *s)
{
    return strpbrk(s, "|&;<>()$`\\\"'") != NULL;
}

static nx_error parse_custom_argv(const char *body, nx_exec_command *out)
{
    if (!tokenize(body, out)) {
        return NX_ERR_PARSE;
    }
    if (out->argc < 2) {
        return NX_ERR_PARSE; /* '@' requires executable and argv[0]. */
    }
    if (out->argv[0][0] != '/' || has_shell_metachar(out->argv[0]) ||
        strlen(out->argv[0]) >= sizeof(out->executable)) {
        return NX_ERR_PARSE;
    }
    (void)memcpy(out->executable, out->argv[0], strlen(out->argv[0]) + 1);
    /* Lookup one slot is already reserved by NX_EXEC_ARGV_MAX. */
    (void)memmove(&out->argv[0], &out->argv[1],
                  (size_t)(out->argc - 1) * sizeof(out->argv[0]));
    out->argc--;
    out->argv[out->argc] = NULL;
    return NX_OK;
}

/* Escape unquoted '$' so the shell performs no parameter or command
 * substitution for ':'. Single-quoted text is already literal. */
static bool escape_dollars(const char *body, nx_exec_command *out)
{
    const char *p = body;
    char *w = out->text;
    char *end = out->text + sizeof(out->text) - 1;
    bool single = false;
    unsigned backslashes = 0;

    while (*p != '\0') {
        char c = *p;

        if (c == '$' && !single && (backslashes % 2u) == 0 && w < end) {
            *w++ = '\\';
        }
        if (w >= end) {
            return false;
        }
        *w++ = c;
        if (!single && c == '\'') {
            single = true;
        } else if (single && c == '\'') {
            single = false;
        }
        if (c == '\\' && !single) {
            backslashes++;
        } else {
            backslashes = 0;
        }
        p++;
    }
    *w = '\0';
    out->shell_command = out->text;
    return true;
}

nx_error nx_exec_command_parse(const char *command, nx_exec_command *out)
{
    const char *body;
    nx_error err;

    if (command == NULL || out == NULL || command[0] == '\0') {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(out, 0, sizeof(*out));
    err = parse_prefixes(command, out, &body);
    if (err != NX_OK) {
        return err;
    }
    if (out->has_custom_argv0) {
        return parse_custom_argv(body, out);
    }
    if (out->no_env_substitution && !escape_dollars(body, out)) {
        return NX_ERR_OVERFLOW;
    }
    if (!out->no_env_substitution) {
        out->shell_command = body;
    }
    return NX_OK;
}

int nx_exec_child_exec(const nx_exec_command *command)
{
    if (command->has_custom_argv0) {
        (void)execv(command->executable, command->argv);
        return errno;
    }
    (void)execl("/bin/sh", "sh", "-c", command->shell_command, (char *)NULL);
    return errno;
}
