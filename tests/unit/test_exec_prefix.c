#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <string.h>

#include "nexora/service/exec-prefix.h"

static void test_plain_and_colon(void)
{
    nx_exec_command cmd;

    NX_CHECK_INT(nx_exec_command_parse("echo $HOME", &cmd), NX_OK);
    NX_CHECK(!cmd.no_env_substitution);
    NX_CHECK_STR(cmd.shell_command, "echo $HOME");
    NX_CHECK_INT(cmd.argc, 0);

    NX_CHECK_INT(nx_exec_command_parse(":printf '%s' \"$HOME\"", &cmd), NX_OK);
    NX_CHECK(cmd.no_env_substitution);
    NX_CHECK_STR(cmd.shell_command, "printf '%s' \"\\$HOME\"");
    NX_CHECK(strstr(cmd.shell_command, "\\$HOME") != NULL);

    NX_CHECK_INT(nx_exec_command_parse(":printf '%s' '$HOME'", &cmd), NX_OK);
    NX_CHECK_STR(cmd.shell_command, "printf '%s' '$HOME'");

    /* An already escaped dollar stays escaped; it must not gain a second
     * backslash and become a literal backslash. */
    NX_CHECK_INT(nx_exec_command_parse(":echo \\$HOME", &cmd), NX_OK);
    NX_CHECK_STR(cmd.shell_command, "echo \\$HOME");

    {
        char long_command[512];
        size_t i;

        long_command[0] = ':';
        for (i = 0; i < 500; i++) {
            long_command[i + 1] = '$';
        }
        long_command[501] = '\0';
        NX_CHECK_INT(nx_exec_command_parse(long_command, &cmd), NX_OK);
        NX_CHECK(strlen(cmd.shell_command) == 1000);
    }
}

static void test_custom_argv(void)
{
    nx_exec_command cmd;

    NX_CHECK_INT(nx_exec_command_parse("@/bin/echo custom hi", &cmd), NX_OK);
    NX_CHECK(cmd.has_custom_argv0);
    NX_CHECK_STR(cmd.executable, "/bin/echo");
    NX_CHECK_INT(cmd.argc, 2);
    NX_CHECK_STR(cmd.argv[0], "custom");
    NX_CHECK_STR(cmd.argv[1], "hi");
    NX_CHECK(cmd.argv[2] == NULL);

    NX_CHECK_INT(nx_exec_command_parse("@/bin/echo 'my argv0' \"two words\"", &cmd), NX_OK);
    NX_CHECK_STR(cmd.argv[0], "my argv0");
    NX_CHECK_STR(cmd.argv[1], "two words");

    NX_CHECK_INT(nx_exec_command_parse("@/bin/echo", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("@echo relative", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("@/bin/echo 'unterminated", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("@/bin/echo|/bin/sh custom", &cmd), NX_ERR_PARSE);
}

static void test_privilege_and_prefix_rules(void)
{
    nx_exec_command cmd;

    NX_CHECK_INT(nx_exec_command_parse("+/bin/true", &cmd), NX_OK);
    NX_CHECK(cmd.full_privileges);
    NX_CHECK_STR(cmd.shell_command, "/bin/true");

    NX_CHECK_INT(nx_exec_command_parse("!/bin/true", &cmd), NX_OK);
    NX_CHECK(cmd.credentials_only);

    NX_CHECK_INT(nx_exec_command_parse("!!/bin/true", &cmd), NX_OK);
    NX_CHECK(cmd.credentials_only);

    NX_CHECK_INT(nx_exec_command_parse("!+/bin/true", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("+!/bin/true", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("@@/bin/true x", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("::echo hi", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse(":", &cmd), NX_ERR_PARSE);
    NX_CHECK_INT(nx_exec_command_parse("", &cmd), NX_ERR_INVALID_ARGUMENT);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_plain_and_colon);
    NX_RUN(test_custom_argv);
    NX_RUN(test_privilege_and_prefix_rules);
    NX_TEST_END();
}
