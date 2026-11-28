/* `nx verify` front end: argument parsing, report rendering, exit code. */
#define _POSIX_C_SOURCE 200809L

#include "nexora/check/check.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static void verify_usage(const char *argv0, FILE *out)
{
    (void)fprintf(out,
                  "usage: nx %s PATH... [options]\n"
                  "\n"
                  "Read-only check of Unit configuration. Never starts, stops or\n"
                  "activates anything, and never creates runtime state.\n"
                  "\n"
                  "PATH may be a directory (all *.service, *.socket and *.timer files\n"
                  "are checked together, including dependencies) or a single unit file.\n"
                  "\n"
                  "layers:\n"
                  "  syntax    section/key/value structure from the shared unit parser\n"
                  "  semantic  required directives, dependency targets, ordering cycles,\n"
                  "            Requires/Conflicts contradictions, Socket/Timer Service=\n"
                  "  unverified  facts this host cannot decide (e.g. missing ExecStart path)\n"
                  "\n"
                  "options:\n"
                  "      --json     print one JSON object per issue plus a summary object\n"
                  "      --strict   treat warnings as failures too\n"
                  "  -h, --help     show this help\n"
                  "\n"
                  "exit codes: 0 no error (warnings allowed), 1 error raised (or warning\n"
                  "with --strict), 2 usage error\n",
                  argv0);
    (void)fprintf(out, "\nsee docs/verify.md for the rule list.\n");
}

int nx_check_cli(int argc, char **argv)
{
    bool json = false;
    bool strict = false;
    bool show_help = false;
    int i;
    int paths = 0;
    int rc;
    static nx_check_report report;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (strcmp(argv[i], "--strict") == 0) {
            strict = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            show_help = true;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            (void)fprintf(stderr, "nx verify: unknown option '%s'\n", argv[i]);
            verify_usage(argc > 0 ? argv[0] : "verify", stderr);
            return 2;
        } else {
            paths++;
        }
    }
    if (show_help) {
        verify_usage(argc > 0 ? argv[0] : "verify", stdout);
        return 0;
    }
    if (paths == 0) {
        (void)fprintf(stderr, "nx verify: no path to check\n");
        verify_usage(argc > 0 ? argv[0] : "verify", stderr);
        return 2;
    }

    nx_check_report_init(&report);
    for (i = 1; i < argc; i++) {
        struct stat st;

        if (argv[i][0] == '-') {
            continue;
        }
        if (stat(argv[i], &st) != 0) {
            (void)nx_check_add(&report, NX_CHECK_ERROR, argv[i], 0, "", "", "",
                               "path does not exist", "确认路径拼写；相对路径基于当前目录");
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            nx_check_dir(&report, argv[i]);
        } else {
            nx_check_file(&report, argv[i]);
        }
    }
    if (json) {
        nx_check_print_json(&report, stdout);
    } else {
        nx_check_print_text(&report, stdout);
    }
    rc = nx_check_exit_code(&report, strict);
    return rc;
}
