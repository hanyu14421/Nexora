/* `nx verify` front end: argument parsing, report rendering, exit code. */
#define _POSIX_C_SOURCE 200809L

#include "nexora/check/check.h"
#include "nexora/check/fix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* System unit directories scanned by --all. The list is explicit so the
 * checker never guesses: a directory that does not exist is skipped and
 * reported as a note, never as a configuration error.
 *
 * `NX_VERIFY_ALL_DIRS` (colon separated) overrides the list for tests and for
 * deployments that install units elsewhere; it never widens the check beyond
 * what the caller asked for. */
static const char *const nx_check_default_all_dirs[] = {
    "/etc/nexora/system",
    "/usr/lib/nexora/system",
    "/run/nexora/system",
};

#define NX_CHECK_ALL_DIRS_MAX 8

static const char *const *nx_check_system_dirs(size_t *count)
{
    static const char *list[NX_CHECK_ALL_DIRS_MAX];
    static char store[512];
    const char *env = getenv("NX_VERIFY_ALL_DIRS");
    size_t n = 0;
    size_t at = 0;

    if (env == NULL || env[0] == '\0') {
        *count = sizeof(nx_check_default_all_dirs) / sizeof(nx_check_default_all_dirs[0]);
        return nx_check_default_all_dirs;
    }
    while (env[at] != '\0' && n < NX_CHECK_ALL_DIRS_MAX && at < sizeof(store) - 1u) {
        size_t start = at;

        while (env[at] != '\0' && env[at] != ':' && at < sizeof(store) - 1u) {
            store[at] = env[at];
            at++;
        }
        store[at] = '\0';
        if (at > start) {
            list[n++] = &store[start];
        }
        if (env[at] == ':') {
            at++;
        }
    }
    *count = n;
    return list;
}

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
                  "      --all      also scan /etc/nexora/system, /usr/lib/nexora/system\n"
                  "                 and /run/nexora/system (absent directories are skipped;\n"
                  "                 NX_VERIFY_ALL_DIRS overrides the list, colon separated)\n"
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
                  "      --fix      apply safe lexical repairs first (section/directive case,\n"
                  "                 one-character name typos, separators, CRLF/BOM); never\n"
                  "                 invents directives or edits values\n"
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
    bool all = false;
    bool fix = false;
    nx_fix_summary fix_summary = {0};
    int skipped_dirs = 0;
    int i;
    int paths = 0;
    int rc;
    static nx_check_report report;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (strcmp(argv[i], "--strict") == 0) {
            strict = true;
        } else if (strcmp(argv[i], "--all") == 0) {
            all = true;
        } else if (strcmp(argv[i], "--fix") == 0) {
            fix = true;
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
    if (paths == 0 && !all) {
        (void)fprintf(stderr, "nx verify: no path to check\n");
        verify_usage(argc > 0 ? argv[0] : "verify", stderr);
        return 2;
    }
    if (fix && json) {
        (void)fprintf(stderr, "nx verify: --fix cannot be combined with --json\n");
        return 2;
    }

    if (fix) {
        if (all) {
            size_t k;
            size_t dir_count = 0;
            const char *const *dirs = nx_check_system_dirs(&dir_count);

            for (k = 0; k < dir_count; k++) {
                struct stat st;

                if (stat(dirs[k], &st) == 0 && S_ISDIR(st.st_mode)) {
                    (void)nx_check_fix_path(dirs[k], &fix_summary, stdout);
                }
            }
        }
        for (i = 1; i < argc; i++) {
            if (argv[i][0] == '-') {
                continue;
            }
            (void)nx_check_fix_path(argv[i], &fix_summary, stdout);
        }
        (void)fprintf(stdout, "fix summary: %zu change(s) in %zu file(s), %zu skipped\n",
                      fix_summary.changes, fix_summary.changed_files, fix_summary.skipped);
        if (fix_summary.errors > 0) {
            (void)fprintf(stderr, "nx verify: %zu file(s) could not be fixed: %s\n",
                          fix_summary.errors, fix_summary.error);
        }
    }
    nx_check_report_init(&report);
    if (all) {
        size_t k;
        size_t found = 0;
        size_t dir_count = 0;
        const char *const *dirs = nx_check_system_dirs(&dir_count);

        for (k = 0; k < dir_count; k++) {
            struct stat st;

            if (stat(dirs[k], &st) != 0 || !S_ISDIR(st.st_mode)) {
                skipped_dirs++;
                continue;
            }
            nx_check_dir(&report, dirs[k]);
            found++;
        }
        if (found == 0) {
            (void)nx_check_add(&report, NX_CHECK_ERROR,
                               dir_count > 0 ? dirs[0] : "NX_VERIFY_ALL_DIRS", 0, "", "", "",
                               "no system unit directory exists (--all found nothing to check)",
                               "确认安装位置，或显式传入目录");
        }
    }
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
    if (skipped_dirs > 0 && !json) {
        (void)fprintf(stderr, "note: %d system unit dir(s) absent and skipped\n", skipped_dirs);
    }
    rc = nx_check_exit_code(&report, strict);
    if (fix_summary.errors > 0 && rc == 0) {
        rc = 1;
    }
    return rc;
}
