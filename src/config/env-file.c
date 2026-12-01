#define _POSIX_C_SOURCE 200809L

#include "nexora/config/env_file.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NX_ENV_FILE_TEXT_MAX 65536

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

static bool valid_key(const char *key, size_t len)
{
    size_t i;

    if (len == 0 || !(key[0] == '_' || isalpha((unsigned char)key[0]))) {
        return false;
    }
    for (i = 1; i < len; i++) {
        if (!(key[i] == '_' || isalnum((unsigned char)key[i]))) {
            return false;
        }
    }
    return true;
}

static bool same_key(const char *a, const char *b)
{
    const char *aeq = strchr(a, '=');
    const char *beq = strchr(b, '=');

    if (aeq == NULL || beq == NULL) {
        return false;
    }
    return (size_t)(aeq - a) == (size_t)(beq - b) && strncmp(a, b, (size_t)(aeq - a)) == 0;
}

/* Later assignments replace earlier ones in place, so callers see one entry
 * per variable and the last writer wins. */
static bool add_entry(char entries[NX_UNIT_ENV_MAX][NX_UNIT_ENV_ITEM_MAX], size_t *count,
                      const char *entry)
{
    size_t i;

    for (i = 0; i < *count; i++) {
        if (same_key(entries[i], entry)) {
            (void)snprintf(entries[i], NX_UNIT_ENV_ITEM_MAX, "%s", entry);
            return true;
        }
    }
    if (*count >= NX_UNIT_ENV_MAX) {
        return false;
    }
    (void)snprintf(entries[*count], NX_UNIT_ENV_ITEM_MAX, "%s", entry);
    (*count)++;
    return true;
}

static nx_error read_file(const char *path, bool optional, char *buf, size_t cap, size_t *len,
                          nx_unit_diag *diag, int line)
{
    struct stat st;
    size_t used = 0;
    int fd;
    char msg[320];

    fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (optional && errno == ENOENT) {
            *len = 0;
            return NX_OK;
        }
        (void)snprintf(msg, sizeof(msg), "cannot open EnvironmentFile '%s'", path);
        diag_set(diag, line, msg);
        return NX_ERR_IO;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (size_t)st.st_size > cap) {
        close(fd);
        (void)snprintf(msg, sizeof(msg),
                       "EnvironmentFile '%s' must be a regular file no larger than 64 KiB",
                       path);
        diag_set(diag, line, msg);
        return NX_ERR_PARSE;
    }
    while (used < cap) {
        ssize_t n = read(fd, buf + used, cap - used);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            (void)snprintf(msg, sizeof(msg), "cannot read EnvironmentFile '%s'", path);
            diag_set(diag, line, msg);
            return NX_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        used += (size_t)n;
    }
    close(fd);
    if (used == cap) {
        (void)snprintf(msg, sizeof(msg), "EnvironmentFile '%s' is too large", path);
        diag_set(diag, line, msg);
        return NX_ERR_PARSE;
    }
    *len = used;
    return NX_OK;
}

static nx_error parse_file(const char *path, bool optional, int file_line,
                           char entries[NX_UNIT_ENV_MAX][NX_UNIT_ENV_ITEM_MAX], size_t *count,
                           nx_unit_diag *diag)
{
    char text[NX_ENV_FILE_TEXT_MAX + 1u];
    size_t len = 0;
    size_t start = 0;
    size_t line = 0;
    nx_error err;

    err = read_file(path, optional, text, sizeof(text), &len, diag, file_line);
    if (err != NX_OK) {
        return err;
    }
    if (len == sizeof(text)) {
        diag_set(diag, file_line, "EnvironmentFile is too large");
        return NX_ERR_PARSE;
    }
    text[len] = '\0';
    while (start < len) {
        size_t end = start;
        size_t key_start;
        size_t key_end;
        size_t value_start;
        size_t value_end;
        char item[NX_UNIT_ENV_ITEM_MAX];
        const char *eq;
        char msg[320];

        line++;
        while (end < len && text[end] != '\n') {
            end++;
        }
        if (end > start && text[end - 1] == '\r') {
            text[end - 1] = '\0';
        } else if (end < len) {
            text[end] = '\0';
        }
        key_start = start;
        while (text[key_start] != '\0' && isspace((unsigned char)text[key_start])) {
            key_start++;
        }
        if (text[key_start] == '\0' || text[key_start] == '#') {
            start = end + 1u;
            continue;
        }
        eq = strchr(text + key_start, '=');
        if (eq == NULL) {
            (void)snprintf(msg, sizeof(msg), "%s: EnvironmentFile line must be KEY=VALUE",
                           path);
            diag_set(diag, file_line, msg);
            return NX_ERR_PARSE;
        }
        key_end = (size_t)(eq - text);
        while (key_end > key_start && isspace((unsigned char)text[key_end - 1])) {
            key_end--;
        }
        if (!valid_key(text + key_start, key_end - key_start)) {
            (void)snprintf(msg, sizeof(msg), "%s: invalid EnvironmentFile key", path);
            diag_set(diag, file_line, msg);
            return NX_ERR_PARSE;
        }
        value_start = (size_t)(eq - text) + 1u;
        while (value_start < len && isspace((unsigned char)text[value_start])) {
            value_start++;
        }
        value_end = strlen(text + value_start);
        while (value_end > 0 && isspace((unsigned char)text[value_start + value_end - 1u])) {
            value_end--;
        }
        if (strchr(text + value_start, '\'') != NULL || strchr(text + value_start, '"') != NULL) {
            (void)snprintf(msg, sizeof(msg),
                           "%s: EnvironmentFile quoting is not supported", path);
            diag_set(diag, file_line, msg);
            return NX_ERR_PARSE;
        }
        if (key_end - key_start == 9u && strncmp(text + key_start, "LISTEN_FDS", 9) == 0) {
            diag_set(diag, file_line, "EnvironmentFile cannot override LISTEN_FDS");
            return NX_ERR_PARSE;
        }
        if (key_end - key_start == 13u && strncmp(text + key_start, "LISTEN_FDNAMES", 13) == 0) {
            diag_set(diag, file_line, "EnvironmentFile cannot override LISTEN_FDNAMES");
            return NX_ERR_PARSE;
        }
        if (key_end - key_start == 9u && strncmp(text + key_start, "LISTEN_PID", 9) == 0) {
            diag_set(diag, file_line, "EnvironmentFile cannot override LISTEN_PID");
            return NX_ERR_PARSE;
        }
        if ((key_end - key_start) + 1u + value_end >= sizeof(item)) {
            (void)snprintf(msg, sizeof(msg), "%s: EnvironmentFile entry is too long", path);
            diag_set(diag, file_line, msg);
            return NX_ERR_PARSE;
        }
        memcpy(item, text + key_start, key_end - key_start);
        item[key_end - key_start] = '=';
        memcpy(item + (key_end - key_start) + 1u, text + value_start, value_end);
        item[(key_end - key_start) + 1u + value_end] = '\0';
        if (!add_entry(entries, count, item)) {
            (void)snprintf(msg, sizeof(msg), "%s: too many EnvironmentFile entries", path);
            diag_set(diag, file_line, msg);
            return NX_ERR_PARSE;
        }
        start = end + 1u;
    }
    return NX_OK;
}

nx_error nx_unit_load_environment_files(nx_unit *unit, nx_unit_diag *diag)
{
    char loaded[NX_UNIT_ENV_MAX][NX_UNIT_ENV_ITEM_MAX];
    char combined[NX_UNIT_ENV_MAX][NX_UNIT_ENV_ITEM_MAX];
    size_t loaded_count = 0;
    size_t combined_count = 0;
    size_t i;
    nx_error err;

    if (unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < unit->environment_file_count; i++) {
        const char *path = unit->environment_file[i];

        if (path[0] != '/') {
            diag_set(diag, unit->environment_file_line[i],
                     "EnvironmentFile= path must be absolute");
            return NX_ERR_PARSE;
        }
        err = parse_file(path, unit->environment_file_optional[i],
                         unit->environment_file_line[i], loaded, &loaded_count, diag);
        if (err != NX_OK) {
            return err;
        }
    }
    if (loaded_count == 0) {
        return NX_OK;
    }
    for (i = 0; i < loaded_count; i++) {
        if (!add_entry(combined, &combined_count, loaded[i])) {
            diag_set(diag, 0, "too many environment entries after EnvironmentFile");
            return NX_ERR_PARSE;
        }
    }
    for (i = 0; i < unit->environment_count; i++) {
        if (!add_entry(combined, &combined_count, unit->environment[i])) {
            diag_set(diag, 0, "too many environment entries after EnvironmentFile");
            return NX_ERR_PARSE;
        }
    }
    for (i = 0; i < combined_count; i++) {
        memcpy(unit->environment[i], combined[i], NX_UNIT_ENV_ITEM_MAX);
    }
    unit->environment_count = combined_count;
    return NX_OK;
}
