#define _POSIX_C_SOURCE 200809L

#include "nexora/log/query.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

bool nx_log_json_field(const char *line, const char *key, char *dst, size_t cap)
{
    char needle[48];
    const char *p;
    size_t used = 0;

    if (line == NULL || key == NULL || dst == NULL || cap == 0) {
        return false;
    }
    dst[0] = '\0';
    if (snprintf(needle, sizeof(needle), "\"%s\":\"", key) >= (int)sizeof(needle)) {
        return false;
    }
    p = strstr(line, needle);
    if (p == NULL) {
        return false;
    }
    p += strlen(needle);
    while (*p != '\0') {
        char ch = *p++;

        if (ch == '"') {
            dst[used] = '\0';
            return true;
        }
        if (ch == '\\') {
            ch = *p++;
            switch (ch) {
            case 'n':
                ch = '\n';
                break;
            case 'r':
                ch = '\r';
                break;
            case 't':
                ch = '\t';
                break;
            case 'b':
                ch = '\b';
                break;
            case 'f':
                ch = '\f';
                break;
            case 'u': {
                unsigned value = 0;
                for (int i = 0; i < 4; i++) {
                    char c = p[i];
                    if (c >= '0' && c <= '9') {
                        value = value * 16u + (unsigned)(c - '0');
                    } else if (c >= 'a' && c <= 'f') {
                        value = value * 16u + (unsigned)(c - 'a' + 10);
                    } else if (c >= 'A' && c <= 'F') {
                        value = value * 16u + (unsigned)(c - 'A' + 10);
                    } else {
                        return false;
                    }
                }
                p += 4;
                ch = (char)(value & 0xff);
                break;
            }
            case '\0':
                return false;
            default:
                break;
            }
        }
        if (used + 1 >= cap) {
            return false;
        }
        dst[used++] = ch;
    }
    return false;
}

bool nx_log_line_matches(const nx_log_query *query, const char *line)
{
    char value[NX_LOG_LINE_MAX];

    if (query == NULL || line == NULL) {
        return false;
    }
    if (query->unit != NULL && query->unit[0] != '\0') {
        if (!nx_log_json_field(line, "unit", value, sizeof(value)) ||
            strcmp(value, query->unit) != 0) {
            return false;
        }
    }
    if (query->module != NULL && query->module[0] != '\0') {
        if (!nx_log_json_field(line, "module", value, sizeof(value)) ||
            strcmp(value, query->module) != 0) {
            return false;
        }
    }
    if (query->has_min_level) {
        nx_log_level level = NX_LOG_INFO;
        if (nx_log_json_field(line, "level", value, sizeof(value)) &&
            nx_log_level_parse(value, &level) && level < query->min_level) {
            return false;
        }
    }
    if (query->since != NULL && query->since[0] != '\0') {
        if (!nx_log_json_field(line, "ts", value, sizeof(value)) ||
            strcmp(value, query->since) < 0) {
            return false;
        }
    }
    if (query->until != NULL && query->until[0] != '\0') {
        if (!nx_log_json_field(line, "ts", value, sizeof(value)) ||
            strcmp(value, query->until) > 0) {
            return false;
        }
    }
    return true;
}

static void print_human(const char *line)
{
    char ts[40] = "-";
    char level[16] = "info";
    char unit[64] = "-";
    char kind[24] = "";
    char old_state[24] = "";
    char new_state[24] = "";
    char msg[NX_LOG_LINE_MAX];

    (void)nx_log_json_field(line, "ts", ts, sizeof(ts));
    (void)nx_log_json_field(line, "level", level, sizeof(level));
    (void)nx_log_json_field(line, "unit", unit, sizeof(unit));
    (void)nx_log_json_field(line, "type", kind, sizeof(kind));
    (void)nx_log_json_field(line, "old", old_state, sizeof(old_state));
    (void)nx_log_json_field(line, "new", new_state, sizeof(new_state));
    if (!nx_log_json_field(line, "msg", msg, sizeof(msg))) {
        msg[0] = '\0';
    }
    (void)printf("%s %-6s %-12s ", ts, level, unit);
    if (kind[0] != '\0') {
        (void)printf("%s", kind);
        if (old_state[0] != '\0' || new_state[0] != '\0') {
            (void)printf(" %s->%s", old_state[0] != '\0' ? old_state : "-",
                         new_state[0] != '\0' ? new_state : "-");
        }
        if (msg[0] != '\0') {
            (void)printf(": ");
        }
    }
    (void)printf("%s\n", msg);
}

static size_t count_matching(FILE *file, const nx_log_query *query)
{
    char *line = NULL;
    size_t cap = 0;
    size_t count = 0;

    while (getline(&line, &cap, file) >= 0) {
        if (nx_log_line_matches(query, line)) {
            count++;
        }
    }
    free(line);
    return count;
}

/* Tail mode needs the number of matching lines before it can decide which ones
 * to print, so the file is read twice instead of buffering everything. */
static void print_lines(FILE *file, const nx_log_query *query, long skip)
{
    char *line = NULL;
    size_t cap = 0;

    while (getline(&line, &cap, file) >= 0) {
        if (!nx_log_line_matches(query, line)) {
            continue;
        }
        if (skip > 0) {
            skip--;
            continue;
        }
        if (query->json) {
            (void)fputs(line, stdout);
        } else {
            print_human(line);
        }
    }
    free(line);
    (void)fflush(stdout);
}

static bool wait_for_file(int *fd_out, FILE **file_out, const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    FILE *file;

    if (fd < 0) {
        return false;
    }
    file = fdopen(fd, "r");
    if (file == NULL) {
        (void)close(fd);
        return false;
    }
    *fd_out = fd;
    *file_out = file;
    return true;
}

static int follow_file(const nx_log_query *query)
{
    struct sigaction sa;
    struct sigaction old_int;
    struct sigaction old_term;
    int fd = -1;
    FILE *file = NULL;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigemptyset(&sa.sa_mask);
    g_stop = 0;
    (void)sigaction(SIGINT, &sa, &old_int);
    (void)sigaction(SIGTERM, &sa, &old_term);

    while (!g_stop) {
        if (file == NULL) {
            if (!wait_for_file(&fd, &file, query->path)) {
                struct timespec delay = {0, 200 * 1000 * 1000L};
                (void)nanosleep(&delay, NULL);
                continue;
            }
        }
        /* A stdio stream that already hit EOF keeps returning EOF until the
         * indicator is cleared; without this, appends would never appear. */
        clearerr(file);
        while ((n = getline(&line, &cap, file)) >= 0) {
            if (query->json) {
                (void)fputs(line, stdout);
            } else {
                print_human(line);
            }
        }
        (void)fflush(stdout);
        if (g_stop) {
            break;
        }
        {
            struct stat file_st;
            struct stat path_st;
            bool rotated = false;

            if (fstat(fd, &file_st) == 0) {
                if (stat(query->path, &path_st) != 0 || path_st.st_ino != file_st.st_ino) {
                    rotated = true;
                }
            } else {
                rotated = true;
            }
            if (rotated) {
                /* Rotation: switch to the new current file and start at its
                 * beginning, so no records are skipped. */
                free(line);
                line = NULL;
                cap = 0;
                (void)fclose(file);
                file = NULL;
                fd = -1;
                continue;
            }
        }
        {
            struct timespec delay = {0, 200 * 1000 * 1000L};
            (void)nanosleep(&delay, NULL);
        }
    }
    free(line);
    if (file != NULL) {
        (void)fclose(file);
    }
    (void)sigaction(SIGINT, &old_int, NULL);
    (void)sigaction(SIGTERM, &old_term, NULL);
    return 0;
}

int nx_log_query_run(const nx_log_query *query)
{
    FILE *file;
    long skip = 0;

    if (query == NULL || query->path == NULL || query->path[0] == '\0') {
        (void)fprintf(stderr, "nx-log: no log file specified\n");
        return 1;
    }
    if (query->follow) {
        return follow_file(query);
    }
    file = fopen(query->path, "r");
    if (file == NULL) {
        (void)fprintf(stderr, "nx-log: cannot open %s: %s\n", query->path, strerror(errno));
        return 1;
    }
    if (query->tail >= 0) {
        size_t total = count_matching(file, query);
        rewind(file);
        skip = (long)total - query->tail > 0 ? (long)total - query->tail : 0;
    }
    print_lines(file, query, skip);
    (void)fclose(file);
    return 0;
}
