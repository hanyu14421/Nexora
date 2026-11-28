/* nx-log: read and follow the JSON Lines log without a binary parser.
 *
 * The command is read-only. It never contacts the manager, never starts a
 * service and never creates runtime state.
 */
#define _POSIX_C_SOURCE 200809L

#include "nexora/log/query.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(const char *argv0, FILE *out)
{
    (void)fprintf(out,
                  "usage: %s --file PATH [options]\n"
                  "\n"
                  "Read a Nexora JSON Lines log.\n"
                  "\n"
                  "options:\n"
                  "  -f, --file PATH     log file to read (required)\n"
                  "  -u, --unit NAME     only records for this unit\n"
                  "  -m, --source NAME   only records from this source component\n"
                  "  -l, --level LEVEL   minimum level: debug|info|notice|warn|error\n"
                  "      --since TIME    include records at or after TIME (ISO-8601)\n"
                  "      --until TIME    include records at or before TIME (ISO-8601)\n"
                  "  -n, --lines N       print the last N matching records\n"
                  "      --follow        keep reading, surviving rotation\n"
                  "      --json          print raw JSON Lines instead of a human line\n"
                  "  -h, --help          show this help\n"
                  "\n"
                  "exit codes: 0 success, 1 read/argument error, 2 usage error\n",
                  argv0);
}

static bool take_value(int argc, char **argv, int *i, const char **out, const char *name)
{
    if (*i + 1 >= argc) {
        (void)fprintf(stderr, "nx-log: %s needs a value\n", name);
        return false;
    }
    *out = argv[++(*i)];
    return true;
}

static bool parse_long(const char *text, long *out)
{
    char *end = NULL;
    long value;

    if (text == NULL || text[0] == '\0') {
        return false;
    }
    value = strtol(text, &end, 10);
    if (end == NULL || *end != '\0' || value < 0) {
        return false;
    }
    *out = value;
    return true;
}

#include "log-cli.h"

int nx_log_cli(int argc, char **argv)
{
    nx_log_query query;
    int status;

    memset(&query, 0, sizeof(query));
    query.tail = -1;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;

        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(argv[0], stdout);
            return 0;
        } else if (strcmp(arg, "-f") == 0 || strcmp(arg, "--file") == 0) {
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            query.path = value;
        } else if (strcmp(arg, "-u") == 0 || strcmp(arg, "--unit") == 0) {
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            query.unit = value;
        } else if (strcmp(arg, "-m") == 0 || strcmp(arg, "--source") == 0) {
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            query.module = value;
        } else if (strcmp(arg, "-l") == 0 || strcmp(arg, "--level") == 0) {
            nx_log_level level = NX_LOG_INFO;
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            if (!nx_log_level_parse(value, &level)) {
                (void)fprintf(stderr, "nx-log: unknown level '%s'\n", value);
                return 2;
            }
            query.min_level = level;
            query.has_min_level = true;
        } else if (strcmp(arg, "--since") == 0) {
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            query.since = value;
        } else if (strcmp(arg, "--until") == 0) {
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            query.until = value;
        } else if (strcmp(arg, "-n") == 0 || strcmp(arg, "--lines") == 0) {
            long lines = 0;
            if (!take_value(argc, argv, &i, &value, arg)) {
                return 2;
            }
            if (!parse_long(value, &lines)) {
                (void)fprintf(stderr, "nx-log: invalid --lines '%s'\n", value);
                return 2;
            }
            query.tail = lines;
        } else if (strcmp(arg, "--follow") == 0) {
            query.follow = true;
        } else if (strcmp(arg, "--json") == 0) {
            query.json = true;
        } else {
            (void)fprintf(stderr, "nx-log: unknown option '%s'\n\n", arg);
            usage(argv[0], stderr);
            return 2;
        }
    }
    if (query.path == NULL) {
        (void)fprintf(stderr, "nx-log: --file is required\n\n");
        usage(argv[0], stderr);
        return 2;
    }
    status = nx_log_query_run(&query);
    return status == 0 ? 0 : 1;
}
