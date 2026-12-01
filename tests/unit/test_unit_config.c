#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "nexora/config/env_expand.h"
#include "tempdir.h"

#include "nexora/config/unit.h"

#include <stdlib.h>
#include <string.h>

static int parse_text_as(const char *name, const char *text, nx_unit *unit, nx_unit_diag *diag)
{
    char dir[256];
    char file[128];
    char path[512];

    if (!nx_tmp_make(dir, sizeof(dir), "unit")) {
        return 0;
    }
    (void)snprintf(file, sizeof(file), "%s.service", name);
    if (!nx_tmp_write(dir, file, text)) {
        return 0;
    }
    (void)snprintf(path, sizeof(path), "%s/%s", dir, file);
    return nx_unit_parse_file(path, unit, diag) == NX_OK;
}

static void nx_test_good_unit(void)
{
    static const char *text =
        "[Unit]\n"
        "Description=Example service\n"
        "Requires=db\n"
        "Wants=cache\n"
        "After=db\n"
        "Before=cache\n"
        "Conflicts=other\n"
        "\n"
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=/bin/sh -c 'sleep 5'\n"
        "ExecStop=/bin/sh -c 'true'\n"
        "Restart=on-failure\n"
        "RestartSec=2\n"
        "TimeoutStartSec=3\n"
        "TimeoutStopSec=1\n"
        "StartLimitBurst=4\n"
        "StartLimitIntervalSec=20\n"
        "RunInCgroup=/v1/svc\n"
        "Environment=FOO=hello world\n"
        "Environment=BAR=second\n"
        "WorkingDirectory=/tmp\n"
        "Umask=0027\n";
    char dir[256];
    char path[512];
    nx_unit unit;
    nx_unit_diag diag;

    if (!nx_tmp_make(dir, sizeof(dir), "cfg")) {
        NX_CHECK(false);
        return;
    }
    if (!nx_tmp_write(dir, "good.service", text)) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(path, sizeof(path), "%s/good.service", dir);
    NX_CHECK_INT(nx_unit_parse_file(path, &unit, &diag), NX_OK);
    NX_CHECK_STR(unit.name, "good");
    NX_CHECK_INT(unit.requires_count, 1);
    NX_CHECK_STR(unit.requires[0], "db");
    NX_CHECK_STR(unit.wants[0], "cache");
    NX_CHECK_STR(unit.after[0], "db");
    NX_CHECK_STR(unit.before[0], "cache");
    NX_CHECK_STR(unit.conflicts[0], "other");
    NX_CHECK_INT(unit.restart, NX_RESTART_ON_FAILURE);
    NX_CHECK_INT(unit.restart_sec, 2);
    NX_CHECK_INT(unit.timeout_start_sec, 3);
    NX_CHECK_INT(unit.timeout_stop_sec, 1);
    NX_CHECK_INT(unit.start_limit_burst, 4);
    NX_CHECK_INT(unit.start_limit_interval_sec, 20);
    NX_CHECK(unit.has_exec_stop);
    NX_CHECK_STR(unit.exec_stop, "/bin/sh -c 'true'");
    NX_CHECK_STR(unit.run_in_cgroup, "/v1/svc");
    NX_CHECK_INT(unit.environment_count, 2);
    NX_CHECK_STR(unit.environment[0], "FOO=hello world");
    NX_CHECK_STR(unit.environment[1], "BAR=second");
    NX_CHECK(unit.has_working_directory);
    NX_CHECK_STR(unit.working_directory, "/tmp");
    NX_CHECK(unit.has_umask);
    NX_CHECK_INT(unit.umask, 0027u);
    NX_CHECK_STR(nx_restart_policy_name(unit.restart), "on-failure");
}

static void nx_test_environment_expansion(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK_INT(setenv("NX_TEST_ENV_BASE", "/srv", 1), 0);
    NX_CHECK_INT(setenv("NX_TEST_ENV_EMPTY", "", 1), 0);
    NX_CHECK(parse_text_as("expand",
                           "[Service]\nExecStart=/bin/true\n"
                           "Environment=BASE=${NX_TEST_ENV_BASE}\n"
                           "Environment=APPDIR=$BASE/app\n"
                           "Environment=LITERAL=$$HOME\n"
                           "Environment=OPT=${NX_TEST_ENV_MISSING:-fallback}\n"
                           "Environment=EMPTY=${NX_TEST_ENV_EMPTY:-fallback}\n"
                           "Environment=SYSPATH=${PATH}\n"
                           "WorkingDirectory=${BASE}\n",
                           &unit, &diag));
    NX_CHECK_INT(unit.environment_count, 6);
    NX_CHECK_STR(unit.environment[0], "BASE=/srv");
    NX_CHECK_STR(unit.environment[1], "APPDIR=/srv/app");
    NX_CHECK_STR(unit.environment[2], "LITERAL=$HOME");
    NX_CHECK_STR(unit.environment[3], "OPT=fallback");
    NX_CHECK_STR(unit.environment[4], "EMPTY=fallback");
    NX_CHECK_STR(unit.environment[5], "SYSPATH=" NX_DEFAULT_PATH);
    NX_CHECK(unit.has_working_directory);
    NX_CHECK_STR(unit.working_directory, "/srv");

    NX_CHECK(parse_text_as("expand_path",
                           "[Service]\nExecStart=/bin/true\n"
                           "Environment=BEFORE=${PATH}\n"
                           "Environment=PATH=\n"
                           "Environment=AFTER=${PATH}\n",
                           &unit, &diag));
    NX_CHECK_INT(unit.environment_count, 3);
    NX_CHECK_STR(unit.environment[0], "BEFORE=" NX_DEFAULT_PATH);
    NX_CHECK_STR(unit.environment[1], "PATH=");
    NX_CHECK_STR(unit.environment[2], "AFTER=");

    NX_CHECK(!parse_text_as("expand_missing",
                            "[Service]\nExecStart=/bin/true\nEnvironment=A=$NX_TEST_ENV_MISSING\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "undefined environment variable") != NULL);
    NX_CHECK(!parse_text_as("expand_bad_form",
                            "[Service]\nExecStart=/bin/true\nEnvironment=A=${BASE:+x}\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "unsupported ${...}") != NULL);
    NX_CHECK(!parse_text_as("expand_cwd",
                            "[Service]\nExecStart=/bin/true\nWorkingDirectory=$NX_TEST_ENV_MISSING\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "undefined environment variable") != NULL);

    {
        char out[16];
        NX_CHECK_INT(nx_env_expand("x", out, sizeof(out), 1, NULL, 1, &diag),
                     NX_ERR_INVALID_ARGUMENT);
        NX_CHECK_INT(nx_env_expand("x", out, sizeof(out), 1, NULL, 0, &diag), NX_OK);
        NX_CHECK_STR(out, "x");
    }
}

static void nx_test_long_environment_name_is_lookup_able(void)
{
    char name[96];
    char text[512];
    nx_unit unit;
    nx_unit_diag diag;
    size_t i;

    name[0] = 'L';
    for (i = 1; i < sizeof(name) - 1u; i++) {
        name[i] = 'A';
    }
    name[sizeof(name) - 1u] = '\0';
    NX_CHECK_INT(setenv(name, "hostvalue", 1), 0);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/true\nEnvironment=LONG=${%s}\n", name);
    NX_CHECK(parse_text_as("longenv", text, &unit, &diag));
    NX_CHECK_INT(unit.environment_count, 1);
    NX_CHECK_STR(unit.environment[0], "LONG=hostvalue");
    (void)unsetenv(name);
}

static void nx_test_unknown_directive_is_rejected(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(!parse_text_as("bad1", "[Service]\nType=simple\nExecStart=/bin/true\nUser=nobody\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "unsupported") != NULL);
    NX_CHECK(!parse_text_as("bad_env1",
                            "[Service]\nExecStart=/bin/true\nEnvironment=NOEQUALS\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "KEY=VALUE") != NULL);
    NX_CHECK(!parse_text_as("bad_env2",
                            "[Service]\nExecStart=/bin/true\nEnvironment=1BAD=x\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "key must match") != NULL);
    NX_CHECK(!parse_text_as("bad_env3",
                            "[Service]\nExecStart=/bin/true\nEnvironment=LISTEN_FDS=1\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "LISTEN_") != NULL);
    NX_CHECK(!parse_text_as("bad_cwd",
                            "[Service]\nExecStart=/bin/true\nWorkingDirectory=relative\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "absolute") != NULL);
    NX_CHECK(!parse_text_as("bad_umask",
                            "[Service]\nExecStart=/bin/true\nUmask=0999\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "octal") != NULL);
    NX_CHECK(!parse_text_as("overflow_umask",
                            "[Service]\nExecStart=/bin/true\nUmask=0010000\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "octal") != NULL);
    NX_CHECK(!parse_text_as("dup_cwd",
                            "[Service]\nExecStart=/bin/true\nWorkingDirectory=/tmp\n"
                            "WorkingDirectory=/var\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate") != NULL);

    NX_CHECK(!parse_text_as("bad2", "[Unit]\nEnvironment=A=1\n[Service]\nExecStart=/bin/true\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "unsupported") != NULL);
}

static void nx_test_duplicate_and_missing_keys(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(!parse_text_as("dup", "[Service]\nExecStart=/bin/true\nExecStart=/bin/false\n", &unit,
                            &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate ExecStart") != NULL);

    NX_CHECK(!parse_text_as("dupcg", "[Service]\nExecStart=/bin/true\n"
                                      "RunInCgroup=/a\nRunInCgroup=/b\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate RunInCgroup") != NULL);

    NX_CHECK(!parse_text_as("missing", "[Service]\nType=simple\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "missing required ExecStart") != NULL);
}

static void nx_test_run_in_cgroup_paths_are_validated(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(!parse_text_as("cgabs", "[Service]\nExecStart=/bin/true\n"
                                      "RunInCgroup=/../escape\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid RunInCgroup") != NULL);
    NX_CHECK(!parse_text_as("cgrel", "[Service]\nExecStart=/bin/true\n"
                                      "RunInCgroup=../escape\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid RunInCgroup") != NULL);
    NX_CHECK(!parse_text_as("cgempty", "[Service]\nExecStart=/bin/true\n"
                                        "RunInCgroup=/a//b\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid RunInCgroup") != NULL);
    NX_CHECK(!parse_text_as("cgtrail", "[Service]\nExecStart=/bin/true\n"
                                        "RunInCgroup=/a/\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid RunInCgroup") != NULL);
    NX_CHECK(!parse_text_as("cgdot", "[Service]\nExecStart=/bin/true\n"
                                      "RunInCgroup=/a/./b\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid RunInCgroup") != NULL);
    NX_CHECK(parse_text_as("cgroot", "[Service]\nExecStart=/bin/true\n"
                                      "RunInCgroup=/\n", &unit, &diag));
    NX_CHECK_STR(unit.run_in_cgroup, "/");
}

static void nx_test_unsupported_types_and_syntax(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(!parse_text_as("forking", "[Service]\nType=forking\nExecStart=/bin/true\n", &unit,
                            &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Kind=process") != NULL);

    NX_CHECK(!parse_text_as("badcmd", "[Service]\nExecStart=\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "empty command") != NULL);

    NX_CHECK(!parse_text_as("install", "[Service]\nExecStart=/bin/true\n[Install]\nWantedBy=multi-user.target\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "unsupported section") != NULL);
}

static void nx_test_lifecycle_section(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_text_as("scripted",
                           "[Lifecycle]\nKind=scripted\n[Service]\nExecStart=/bin/true\n",
                           &unit, &diag));
    NX_CHECK_INT(unit.kind, NX_UNIT_KIND_SCRIPTED);
    NX_CHECK_INT(unit.ready, NX_UNIT_READY_EXIT);

    NX_CHECK(parse_text_as("internal", "[Lifecycle]\nKind=internal\n", &unit, &diag));
    NX_CHECK_INT(unit.kind, NX_UNIT_KIND_INTERNAL);
    NX_CHECK_INT(unit.ready, NX_UNIT_READY_IMMEDIATE);

    NX_CHECK(!parse_text_as("badready",
                            "[Lifecycle]\nKind=process\nReady=exit\n[Service]\n"
                            "ExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "not valid for Kind") != NULL);

    NX_CHECK(!parse_text_as("badkind", "[Lifecycle]\nKind=daemon\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Kind= must be") != NULL);

    NX_CHECK(!parse_text_as("kindtype",
                            "[Lifecycle]\nKind=scripted\n[Service]\nType=simple\n"
                            "ExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "conflicts with") != NULL);

    NX_CHECK(!parse_text_as("internalexec",
                            "[Lifecycle]\nKind=internal\n[Service]\nExecStart=/bin/true\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "cannot declare ExecStart") != NULL);

    NX_CHECK(!parse_text_as("grouprestart",
                            "[Lifecycle]\nKind=group\n[Service]\nRestart=always\n",
                            &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Restart") != NULL);

    NX_CHECK(!parse_text_as("scriptedrestart",
                            "[Lifecycle]\nKind=scripted\n[Service]\n"
                            "ExecStart=/bin/true\nRestart=always\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Restart") != NULL);

    NX_CHECK(!parse_text_as("readyfirst",
                            "[Lifecycle]\nReady=immediate\nKind=process\n[Service]\n"
                            "ExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "not valid for Kind") != NULL);

    NX_CHECK(parse_text_as("group", "[Lifecycle]\nKind=group\n[Unit]\nRequires=a\n",
                           &unit, &diag));
    NX_CHECK_INT(unit.kind, NX_UNIT_KIND_GROUP);
}

static void nx_test_shared_syntax_lexer(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_text_as("bom",
                           "\xEF\xBB\xBF[Service]\r\nExecStart=/bin/true\r\n",
                           &unit, &diag));
    NX_CHECK_STR(unit.exec_start, "/bin/true");

    NX_CHECK(!parse_text_as("bomkey",
                            "[Service]\n\xEF\xBB\xBF" "ExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid directive name") != NULL);

    NX_CHECK(!parse_text_as("badkey", "[Service]\nBad Key=1\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid directive name") != NULL);
    NX_CHECK_INT(diag.line, 2);

    NX_CHECK(!parse_text_as("badsection", "[Service!]\nExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid section name") != NULL);

    NX_CHECK(!parse_text_as("outsection", "ExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "outside a section") != NULL);

    NX_CHECK(!parse_text_as("ctrl",
                            "[Unit]\nDescription=bad\001value\n[Service]\n"
                            "ExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "control character") != NULL);
}

static void nx_test_dependency_suffix_normalization(void)
{
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_text_as("suffix",
                           "[Unit]\nRequires=db.service cache web.socket job.timer\n"
                           "[Service]\nExecStart=/bin/true\n", &unit, &diag));
    NX_CHECK_INT(unit.requires_count, 4);
    NX_CHECK_STR(unit.requires[0], "db");
    NX_CHECK_STR(unit.requires[1], "cache");
    NX_CHECK_STR(unit.requires[2], "web.socket");
    NX_CHECK_STR(unit.requires[3], "job.timer");
}


static void nx_test_environment_file_and_optional_cwd(void)
{
    char dir[256];
    char envfile[384];
    char text[768];
    char unitpath[512];
    nx_unit unit;
    nx_unit_diag diag;

    if (!nx_tmp_make(dir, sizeof(dir), "envfile")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(envfile, sizeof(envfile), "%s/service.env", dir);
    NX_CHECK(nx_tmp_write(dir, "service.env",
                          "# comment\n"
                          "BASE=/srv\n"
                          "DUP=file-first\n"
                          "DUP=file-last\n"
                          "EMPTY=\n"
                          " SPACED = padded \n"
                          "LITERAL=$BASE/literal\n"));
    (void)snprintf(text, sizeof(text),
                   "[Service]\n"
                   "ExecStart=/bin/true\n"
                   "EnvironmentFile=%s\n"
                   "Environment=EXPLICIT=1\n"
                   "Environment=DUP=explicit\n"
                   "WorkingDirectory=-%s/missing\n",
                   envfile, dir);
    NX_CHECK(nx_tmp_write(dir, "env.service", text));
    (void)snprintf(unitpath, sizeof(unitpath), "%s/env.service", dir);
    NX_CHECK_INT(nx_unit_parse_file(unitpath, &unit, &diag), NX_OK);
    NX_CHECK_INT(unit.environment_file_count, 1);
    NX_CHECK_INT(unit.environment_count, 6);
    NX_CHECK_STR(unit.environment[0], "BASE=/srv");
    NX_CHECK_STR(unit.environment[1], "DUP=explicit");
    NX_CHECK_STR(unit.environment[2], "EMPTY=");
    NX_CHECK_STR(unit.environment[3], "SPACED=padded");
    NX_CHECK_STR(unit.environment[4], "LITERAL=$BASE/literal");
    NX_CHECK_STR(unit.environment[5], "EXPLICIT=1");
    NX_CHECK(unit.has_working_directory);
    NX_CHECK(unit.working_directory_optional);
    NX_CHECK(strstr(unit.working_directory, "/missing") != NULL);

    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/true\nEnvironmentFile=-/definitely/not/here.env\n");
    NX_CHECK(parse_text_as("envoptional", text, &unit, &diag));
    NX_CHECK_INT(unit.environment_count, 0);

    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/true\nEnvironmentFile=/definitely/not/here.env\n");
    NX_CHECK(!parse_text_as("envmissing", text, &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "EnvironmentFile") != NULL);

    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/true\nWorkingDirectory=-relative\n");
    NX_CHECK(!parse_text_as("cwdoptionalbad", text, &unit, &diag));

    (void)snprintf(envfile, sizeof(envfile), "%s/bad.env", dir);
    NX_CHECK(nx_tmp_write(dir, "bad.env", "NO_EQUALS\n"));
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/true\nEnvironmentFile=%s\n", envfile);
    NX_CHECK(!parse_text_as("envbadline", text, &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "KEY=VALUE") != NULL);
}

static void nx_test_load_dir_reports_filename(void)
{
    char dir[256];
    nx_unit units[NX_UNIT_MAX];
    size_t count = 0;
    nx_unit_diag diag;

    if (!nx_tmp_make(dir, sizeof(dir), "load")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "one.service",
                          "[Unit]\nDescription=one\n[Service]\nExecStart=/bin/sleep 10\n"));
    NX_CHECK(nx_tmp_write(dir, "two.service", "[Service]\nNotAKey=1\n"));
    NX_CHECK_INT(nx_unit_load_dir(dir, units, NX_UNIT_MAX, &count, &diag), NX_ERR_PARSE);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "two.service") != NULL);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_good_unit);
    NX_RUN(nx_test_environment_expansion);
    NX_RUN(nx_test_long_environment_name_is_lookup_able);
    NX_RUN(nx_test_unknown_directive_is_rejected);
    NX_RUN(nx_test_duplicate_and_missing_keys);
    NX_RUN(nx_test_run_in_cgroup_paths_are_validated);
    NX_RUN(nx_test_unsupported_types_and_syntax);
    NX_RUN(nx_test_lifecycle_section);
    NX_RUN(nx_test_shared_syntax_lexer);
    NX_RUN(nx_test_dependency_suffix_normalization);
    NX_RUN(nx_test_environment_file_and_optional_cwd);
    NX_RUN(nx_test_load_dir_reports_filename);
    NX_TEST_END();
}
