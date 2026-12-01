/* L5 scenario: a real runtime owns a small dependency tree while `nx ctl`
 * drives it. The scenario asserts the observable invariants that unit tests
 * cannot prove on their own:
 *   - restart keeps a required dependency running (release=false)
 *   - explicit stop releases the now-unneeded dependency
 *   - shutdown exits the runtime and removes its control socket
 * All failure paths after runtime start converge on scenario_cleanup().
 */
#define _POSIX_C_SOURCE 200809L

#include "scenario_runtime.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int write_service(const char *root, const char *name, const char *requires,
                         const char *pid_name)
{
    char body[1200];
    char file[96];

    (void)snprintf(body, sizeof(body),
                   "[Unit]\n%s[Lifecycle]\nKind=process\nReady=exec\n"
                   "[Service]\nExecStart=/bin/sh -c 'echo $$ > %s/%s; exec /bin/sleep 30'\n"
                   "TimeoutStopSec=2\n",
                   requires == NULL ? "" : requires, root, pid_name);
    (void)snprintf(file, sizeof(file), "%s.service", name);
    return nx_tmp_write(root, file, body);
}

static void test_runtime_dependency_restart(void)
{
    char root[256];
    char state[320];
    char control[384];
    char root_pid_file[384];
    char dep_pid_file[384];
    char out[2048];
    pid_t runtime = -1;
    pid_t root_pid = 0;
    pid_t dep_pid = 0;
    pid_t new_root_pid = 0;
    pid_t tracked[2];

    if (!nx_tmp_make(root, sizeof(root), "scenario-tree")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(root_pid_file, sizeof(root_pid_file), "%s/root.pid", root);
    (void)snprintf(dep_pid_file, sizeof(dep_pid_file), "%s/dep.pid", root);
    NX_REQUIRE(write_service(root, "dep", NULL, "dep.pid"));
    NX_REQUIRE(write_service(root, "root", "Requires=dep\n", "root.pid"));
    NX_REQUIRE(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    runtime = start_runtime(root, state);
    NX_REQUIRE(runtime > 0);

    if (!wait_for_path(control, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (run_ctl(control, "start root", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!wait_for_path(root_pid_file, 30) || !wait_for_path(dep_pid_file, 30)) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!read_pid(root_pid_file, &root_pid) || !read_pid(dep_pid_file, &dep_pid)) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(kill(root_pid, 0) == 0);
    NX_CHECK(kill(dep_pid, 0) == 0);

    /* Restart uses release=false: the dependency must not be torn down and
     * restarted underneath the service. */
    if (run_ctl(control, "restart root", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!wait_for_pid_change(root_pid_file, root_pid, &new_root_pid, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(new_root_pid != root_pid);
    NX_CHECK(wait_for_gone(root_pid, 50));
    NX_CHECK(kill(dep_pid, 0) == 0);
    {
        pid_t current_dep = 0;
        NX_CHECK(read_pid(dep_pid_file, &current_dep));
        if (current_dep != 0) {
            NX_CHECK_INT(current_dep, dep_pid);
        }
    }

    /* Explicit stop releases the dependency that is no longer required. */
    if (run_ctl(control, "stop root", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(wait_for_gone(new_root_pid, 50));
    NX_CHECK(wait_for_gone(dep_pid, 50));

    if (run_ctl(control, "shutdown poweroff", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "OK shutdown") != NULL);
    NX_CHECK_INT(stop_runtime(runtime), SCENARIO_RUNTIME_OK);
    runtime = -1;
    NX_CHECK(access(control, F_OK) != 0);

cleanup:
    tracked[0] = root_pid;
    tracked[1] = dep_pid;
    scenario_cleanup(runtime, control, root, tracked, 2);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_runtime_dependency_restart);
    NX_TEST_END();
}
