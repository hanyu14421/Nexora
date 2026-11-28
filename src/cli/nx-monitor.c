#define _POSIX_C_SOURCE 200809L

#include "nx-ctl.h"

#include <stdio.h>
#include <string.h>

static void usage(FILE *out)
{
    (void)fprintf(out,
                  "usage: nx-monitor [--control=PATH | --unit-dir=DIR | --state-dir=DIR]\n"
                  "                  [--once] [since=N]\n"
                  "\n"
                  "Subscribes to the running nx-runtime event stream. `since=N` starts\n"
                  "at event sequence N; without it the stream starts at the next event.\n"
                  "`--once` prints one event and exits. Ctrl-C or SIGTERM exits cleanly.\n");
}

/* nx-monitor is dinit-monitor's counterpart: a subscribe-only view over the
 * runtime event stream. It accepts path/once/since options and rejects every
 * lifecycle command so it cannot accidentally mutate the runtime. */
int main(int argc, char **argv)
{
    char *args[40];
    const char *since = NULL;
    int n = 0;
    int i;

    if (argc > 36) {
        (void)fprintf(stderr, "nx-monitor: too many arguments\n");
        return 2;
    }
    args[n++] = (char *)"nx-monitor";
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strncmp(argv[i], "--control=", 10) == 0 ||
            strncmp(argv[i], "--unit-dir=", 11) == 0 ||
            strncmp(argv[i], "--state-dir=", 12) == 0 ||
            strcmp(argv[i], "--once") == 0) {
            args[n++] = argv[i];
            continue;
        }
        if (strncmp(argv[i], "since=", 6) == 0) {
            if (since != NULL) {
                (void)fprintf(stderr, "nx-monitor: since= given twice\n");
                return 2;
            }
            since = argv[i];
            continue;
        }
        (void)fprintf(stderr, "nx-monitor: unexpected argument '%s'\n", argv[i]);
        usage(stderr);
        return 2;
    }
    args[n++] = (char *)"subscribe";
    if (since != NULL) {
        args[n++] = (char *)since;
    }
    args[n] = NULL;
    return nx_ctl_cli(n, args);
}
