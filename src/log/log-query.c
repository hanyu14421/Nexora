/* Query side: record filtering, human formatting, tail and follow modes.
 *
 * Field extraction walks the JSON object member by member instead of searching
 * for `"key":"`. Substring search would match text inside `msg`, so a record
 * whose message mentions `"unit":"web"` could be filtered into the wrong unit;
 * the scanner here only looks at top level keys and handles escapes, including
 * surrogate pairs in \uXXXX, correctly.
 */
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

#define NX_QUERY_KEY_MAX 64

static volatile sig_atomic_t g_stop = 0;

static void on_stop(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void skip_ws(const char **p)
{
    while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') {
        (*p)++;
    }
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool read_u4(const char *p, unsigned *out)
{
    unsigned value = 0;
    int i;

    for (i = 0; i < 4; i++) {
        int digit = hex_value(p[i]);

        if (digit < 0) {
            return false;
        }
        value = value * 16u + (unsigned)digit;
    }
    *out = value;
    return true;
}

/* Append one code point as UTF-8. Returns false when it does not fit. */
static bool put_codepoint(char *dst, size_t cap, size_t *used, unsigned cp)
{
    if (cp < 0x80) {
        if (*used + 1 >= cap) {
            return false;
        }
        dst[(*used)++] = (char)cp;
        return true;
    }
    if (cp < 0x800) {
        if (*used + 2 >= cap) {
            return false;
        }
        dst[(*used)++] = (char)(0xc0 | (cp >> 6));
        dst[(*used)++] = (char)(0x80 | (cp & 0x3fu));
        return true;
    }
    if (cp < 0x10000) {
        if (*used + 3 >= cap) {
            return false;
        }
        dst[(*used)++] = (char)(0xe0 | (cp >> 12));
        dst[(*used)++] = (char)(0x80 | ((cp >> 6) & 0x3fu));
        dst[(*used)++] = (char)(0x80 | (cp & 0x3fu));
        return true;
    }
    if (cp <= 0x10ffff) {
        if (*used + 4 >= cap) {
            return false;
        }
        dst[(*used)++] = (char)(0xf0 | (cp >> 18));
        dst[(*used)++] = (char)(0x80 | ((cp >> 12) & 0x3fu));
        dst[(*used)++] = (char)(0x80 | ((cp >> 6) & 0x3fu));
        dst[(*used)++] = (char)(0x80 | (cp & 0x3fu));
        return true;
    }
    return false;
}

/* Parse one JSON string body starting at the opening quote. `dst` may be NULL
 * to skip the value; a key longer than `cap` is reported as too long. */
static bool parse_json_string(const char **p, char *dst, size_t cap, size_t *len_out)
{
    size_t used = 0;

    if (**p != '"') {
        return false;
    }
    (*p)++;
    while (**p != '\0') {
        char ch = **p;

        if (ch == '"') {
            (*p)++;
            if (dst != NULL && cap > 0) {
                dst[used < cap ? used : cap - 1] = '\0';
            }
            if (len_out != NULL) {
                *len_out = used;
            }
            return dst == NULL || used < cap;
        }
        if (ch == '\\') {
            unsigned cp;
            unsigned low;

            (*p)++;
            switch (**p) {
            case '"':
            case '\\':
            case '/':
                ch = **p;
                break;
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
                if (!read_u4((*p) + 1, &cp)) {
                    return false;
                }
                (*p) += 4;
                /* Surrogate pair: the low half must follow as \uXXXX. */
                if (cp >= 0xd800u && cp <= 0xdbffu && (*p)[1] == '\\' && (*p)[2] == 'u' &&
                    read_u4((*p) + 3, &low) && low >= 0xdc00u && low <= 0xdfffu) {
                    cp = 0x10000u + ((cp - 0xd800u) << 10) + (low - 0xdc00u);
                    (*p) += 6;
                } else if (cp >= 0xd800u && cp <= 0xdfffu) {
                    return false; /* lone surrogate: not representable */
                }
                if (dst != NULL && !put_codepoint(dst, cap, &used, cp)) {
                    return false;
                }
                (*p)++;
                continue;
            }
            case '\0':
                return false;
            default:
                return false;
            }
            (*p)++;
        } else {
            (*p)++;
        }
        if (dst != NULL) {
            if (!put_codepoint(dst, cap, &used, (unsigned)(unsigned char)ch)) {
                return false;
            }
        } else {
            used++;
        }
    }
    return false;
}

/* Skip any JSON value (string, number, literal, object, array). */
static bool skip_json_value(const char **p)
{
    skip_ws(p);
    switch (**p) {
    case '"': {
        size_t len = 0;

        return parse_json_string(p, NULL, 0, &len);
    }
    case '{':
    case '[': {
        char open = **p;
        char close = open == '{' ? '}' : ']';
        int depth = 0;

        while (**p != '\0') {
            if (**p == '"') {
                size_t len = 0;

                if (!parse_json_string(p, NULL, 0, &len)) {
                    return false;
                }
                continue;
            }
            if (**p == open) {
                depth++;
            } else if (**p == close) {
                depth--;
                (*p)++;
                if (depth == 0) {
                    return true;
                }
                continue;
            }
            (*p)++;
        }
        return false;
    }
    default:
        while (**p != '\0' && **p != ',' && **p != '}') {
            (*p)++;
        }
        return **p != '\0';
    }
}

bool nx_log_json_field(const char *line, const char *key, char *dst, size_t cap)
{
    const char *p;
    size_t skip_len = 0;

    if (line == NULL || key == NULL || dst == NULL || cap == 0) {
        return false;
    }
    dst[0] = '\0';
    p = strchr(line, '{');
    if (p == NULL) {
        return false;
    }
    p++;
    while (true) {
        char name[NX_QUERY_KEY_MAX];

        skip_ws(&p);
        if (*p == '}') {
            return false;
        }
        if (!parse_json_string(&p, name, sizeof(name), &skip_len)) {
            return false;
        }
        skip_ws(&p);
        if (*p != ':') {
            return false;
        }
        p++;
        skip_ws(&p);
        if (strcmp(name, key) == 0) {
            /* The requested field must be a string; a numeric or nested value
             * does not match, and must not be mistaken for an empty string. */
            return parse_json_string(&p, dst, cap, &skip_len);
        }
        if (!skip_json_value(&p)) {
            return false;
        }
        skip_ws(&p);
        if (*p != ',') {
            return false;
        }
        p++;
    }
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

static void emit_line(const nx_log_query *query, const char *line)
{
    if (query->json) {
        (void)fputs(line, stdout);
    } else {
        print_human(line);
    }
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
        emit_line(query, line);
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

static void install_handlers(struct sigaction *old_int, struct sigaction *old_term)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigemptyset(&sa.sa_mask);
    g_stop = 0;
    (void)sigaction(SIGINT, &sa, old_int);
    (void)sigaction(SIGTERM, &sa, old_term);
}

/* Follow applies the same filters as a plain query: the initial tail and every
 * appended record go through nx_log_line_matches. */
static int follow_file(const nx_log_query *query)
{
    struct sigaction old_int;
    struct sigaction old_term;
    int fd = -1;
    FILE *file = NULL;
    char *line = NULL;
    size_t cap = 0;

    install_handlers(&old_int, &old_term);
    while (!g_stop) {
        if (file == NULL) {
            if (!wait_for_file(&fd, &file, query->path)) {
                struct timespec delay = {0, 200 * 1000 * 1000L};
                (void)nanosleep(&delay, NULL);
                continue;
            }
            /* Initial content: last N matching records when -n was given,
             * otherwise the whole matching history. */
            if (query->tail >= 0) {
                size_t total = count_matching(file, query);
                long skip = (long)total - query->tail;
                rewind(file);
                print_lines(file, query, skip > 0 ? skip : 0);
            } else {
                print_lines(file, query, 0);
            }
        }
        /* A stdio stream that already hit EOF keeps returning EOF until the
         * indicator is cleared; without this, appends would never appear. */
        clearerr(file);
        for (;;) {
            ssize_t got = getline(&line, &cap, file);
            if (got < 0) {
                break;
            }
            if (nx_log_line_matches(query, line)) {
                emit_line(query, line);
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
