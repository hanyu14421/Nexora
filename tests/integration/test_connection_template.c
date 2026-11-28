#define _POSIX_C_SOURCE 200809L

#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"
#include "../../src/service/process_internal.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static const char *resolve_helper(char *buf, size_t cap)
{
    if (access(NX_TEMPLATE_HELPER, X_OK) == 0) {
        (void)snprintf(buf, cap, "%s", NX_TEMPLATE_HELPER);
    } else {
        (void)snprintf(buf, cap, "build/tests/nx_test_template_service");
    }
    return buf;
}

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }
    (void)fprintf(f, "%s", text);
    (void)fclose(f);
    return 0;
}

static int wait_for_path(const char *path)
{
    size_t i;
    for (i = 0; i < 200; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        if (access(path, F_OK) == 0) {
            return 0;
        }
        (void)nanosleep(&ts, NULL);
    }
    return -1;
}

static int check_leader_exit_group_supervised(void)
{
    char root[] = "/tmp/nx-handler-group-XXXXXX";
    char units[300];
    char logs[300];
    char file[400];
    char child_file[400];
    char text[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_instance *inst;
    nx_activation_packet pkt;
    int sv[2];
    size_t i;

    CHECK(mkdtemp(root) != NULL);
    (void)snprintf(units, sizeof(units), "%s/units", root);
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    CHECK(mkdir(units, 0700) == 0);
    CHECK(mkdir(logs, 0700) == 0);
    (void)snprintf(child_file, sizeof(child_file), "%s/child.pid", root);
    (void)snprintf(file, sizeof(file), "%s/child@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "TimeoutStopSec=1\n", child_file);
    CHECK(write_file(file, text) == 0);
    nx_manager_init(&mgr);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 4;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "child@");
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
    (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
    CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    CHECK(wait_for_path(child_file) == 0);
    for (i = 0; i < 300; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        if (mgr.instances[0].has_proc &&
            nx_lifecycle_state(&mgr.instances[0].life) == NX_SERVICE_FAILED) {
            break;
        }
        (void)nanosleep(&ts, NULL);
    }
    inst = &mgr.instances[0];
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(inst->active);
    CHECK(inst->has_proc);
    CHECK(inst->group_kill_sent);
    CHECK(fcntl(sv[0], F_GETFD) != -1);
    for (i = 0; i < 300 && nx_manager_instance_count(&mgr) > 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    CHECK(nx_manager_instance_count(&mgr) == 0);
    CHECK(fcntl(sv[0], F_GETFD) == -1);
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    close(sv[1]);
    return 0;
}

static unsigned handler_kill_failures;

static nx_error fail_handler_kill(nx_proc *proc, int sig)
{
    if (handler_kill_failures > 0) {
        handler_kill_failures--;
        return NX_ERR_IO;
    }
    return nx_proc_signal(proc, sig);
}

static int check_handler_kill_failure_retries(void)
{
    char root[] = "/tmp/nx-handler-retry-XXXXXX";
    char units[300];
    char logs[300];
    char file[400];
    char child_file[400];
    char text[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_activation_packet pkt;
    int sv[2];
    size_t i;

    CHECK(mkdtemp(root) != NULL);
    (void)snprintf(units, sizeof(units), "%s/units", root);
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    CHECK(mkdir(units, 0700) == 0);
    CHECK(mkdir(logs, 0700) == 0);
    (void)snprintf(child_file, sizeof(child_file), "%s/child.pid", root);
    (void)snprintf(file, sizeof(file), "%s/retry@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "TimeoutStopSec=1\n", child_file);
    CHECK(write_file(file, text) == 0);
    nx_manager_init(&mgr);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 4;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "retry@");
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
    (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
    CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    CHECK(wait_for_path(child_file) == 0);
    handler_kill_failures = 1;
    nx_mgr_set_kill_hook(fail_handler_kill);
    for (i = 0; i < 300; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        if (mgr.instances[0].has_proc &&
            nx_lifecycle_state(&mgr.instances[0].life) == NX_SERVICE_FAILED) {
            break;
        }
        (void)nanosleep(&ts, NULL);
    }
    CHECK(mgr.instances[0].has_proc);
    CHECK(!mgr.instances[0].group_kill_sent);
    CHECK(fcntl(sv[0], F_GETFD) != -1);
    CHECK(strstr(nx_manager_error_message(&mgr), "SIGKILL failed") != NULL);
    for (i = 0; i < 300 && nx_manager_instance_count(&mgr) > 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    CHECK(nx_manager_instance_count(&mgr) == 0);
    CHECK(fcntl(sv[0], F_GETFD) == -1);
    nx_mgr_set_kill_hook(NULL);
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    close(sv[1]);
    return 0;
}

static int check_handler_external_reap_identity_lost(void)
{
    char root[] = "/tmp/nx-handler-identity-XXXXXX";
    char units[300];
    char logs[300];
    char file[400];
    char child_file[400];
    char text[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_instance *inst;
    nx_activation_packet pkt;
    int sv[2];
    int status = 0;
    size_t i;

    CHECK(mkdtemp(root) != NULL);
    (void)snprintf(units, sizeof(units), "%s/units", root);
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    CHECK(mkdir(units, 0700) == 0);
    CHECK(mkdir(logs, 0700) == 0);
    (void)snprintf(child_file, sizeof(child_file), "%s/child.pid", root);
    (void)snprintf(file, sizeof(file), "%s/lost@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "TimeoutStopSec=1\n", child_file);
    CHECK(write_file(file, text) == 0);
    nx_manager_init(&mgr);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 4;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "lost@");
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
    (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
    CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    CHECK(wait_for_path(child_file) == 0);
    inst = &mgr.instances[0];
    CHECK(waitpid(inst->proc.pid, &status, 0) == inst->proc.pid);
    for (i = 0; i < 300; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        if (inst->has_proc && inst->proc.identity_lost) {
            break;
        }
        (void)nanosleep(&ts, NULL);
    }
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(inst->active);
    CHECK(inst->has_proc);
    CHECK(inst->proc.identity_lost);
    CHECK((inst->proc.containment != NULL) == inst->group_kill_sent); /* cgroup identity survives reap */
    CHECK(nx_lifecycle_state(&inst->life) == NX_SERVICE_FAILED);
    CHECK(fcntl(sv[0], F_GETFD) != -1);
    CHECK(nx_manager_shutdown(&mgr) == NX_ERR_IO);
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(inst->has_proc);
    CHECK(fcntl(sv[0], F_GETFD) != -1);
    {
        char pidbuf[32];
        FILE *f = fopen(child_file, "r");
        long child = 0;
        CHECK(f != NULL);
        if (fgets(pidbuf, sizeof(pidbuf), f) != NULL) {
            child = strtol(pidbuf, NULL, 10);
        }
        (void)fclose(f);
        CHECK(child > 0);
        (void)kill((pid_t)child, SIGKILL);
    }
    for (i = 0; i < 400 && nx_manager_instance_count(&mgr) > 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    CHECK(nx_manager_instance_count(&mgr) == 0);
    CHECK(fcntl(sv[0], F_GETFD) == -1);
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    close(sv[1]);
    return 0;
}

static int handler_scan_calls;

static nx_proc_group_scan handler_scan_race(pid_t pgid, pid_t exclude)
{
    (void)pgid;
    (void)exclude;
    handler_scan_calls++;
    return handler_scan_calls == 1 ? NX_PROC_SCAN_EMPTY : NX_PROC_SCAN_MEMBER;
}

static nx_error reject_handler_kill(nx_proc *proc, int sig)
{
    (void)proc;
    (void)sig;
    return NX_ERR_IO;
}

static int check_handler_scan_race_keeps_resources(void)
{
    char root[] = "/tmp/nx-handler-scan-XXXXXX";
    char units[300];
    char logs[300];
    char file[400];
    char child_file[400];
    char text[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_activation_packet pkt;
    int sv[2];
    size_t i;

    CHECK(mkdtemp(root) != NULL);
    (void)snprintf(units, sizeof(units), "%s/units", root);
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    CHECK(mkdir(units, 0700) == 0);
    CHECK(mkdir(logs, 0700) == 0);
    (void)snprintf(child_file, sizeof(child_file), "%s/child.pid", root);
    (void)snprintf(file, sizeof(file), "%s/scan@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "TimeoutStopSec=1\n", child_file);
    CHECK(write_file(file, text) == 0);
    nx_manager_init(&mgr);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 4;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "scan@");
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
    (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
    CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    CHECK(wait_for_path(child_file) == 0);
    handler_scan_calls = 0;
    nx_proc_set_scan_hook(handler_scan_race);
    nx_mgr_set_kill_hook(reject_handler_kill);
    for (i = 0; i < 300; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        if (mgr.instances[0].proc.exited) {
            break;
        }
        (void)nanosleep(&ts, NULL);
    }
    CHECK(mgr.instances[0].proc.exited);
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(mgr.instances[0].has_proc);
    CHECK(!mgr.instances[0].proc.reaped);
    CHECK(nx_lifecycle_state(&mgr.instances[0].life) != NX_SERVICE_STOPPED);
    CHECK(fcntl(sv[0], F_GETFD) != -1);
    nx_proc_set_scan_hook(NULL);
    nx_mgr_set_kill_hook(NULL);
    {
        char pidbuf[32];
        FILE *f = fopen(child_file, "r");
        long child = 0;
        CHECK(f != NULL);
        if (fgets(pidbuf, sizeof(pidbuf), f) != NULL) {
            child = strtol(pidbuf, NULL, 10);
        }
        (void)fclose(f);
        CHECK(child > 0);
        (void)kill((pid_t)child, SIGKILL);
    }
    for (i = 0; i < 400 && nx_manager_instance_count(&mgr) > 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    CHECK(nx_manager_instance_count(&mgr) == 0);
    CHECK(fcntl(sv[0], F_GETFD) == -1);
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    close(sv[1]);
    return 0;
}

int main(void)
{
    char root[] = "/tmp/nx-template-XXXXXX";
    char units[300];
    char logs[300];
    char file[400];
    char text[1024];
    char name[128];
    char log_path[512];
    char helper[512];
    nx_manager mgr;
    nx_unit_diag diag;
    int sv[2];
    char buf[512];
    size_t i;

    (void)signal(SIGPIPE, SIG_IGN);
    CHECK(mkdtemp(root) != NULL);
    (void)snprintf(units, sizeof(units), "%s/units", root);
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    CHECK(mkdir(units, 0700) == 0);
    CHECK(mkdir(logs, 0700) == 0);

    (void)snprintf(file, sizeof(file), "%s/dep.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/sh -c 'echo dep > %s/dep.txt'\n", root);
    CHECK(write_file(file, text) == 0);
    (void)snprintf(file, sizeof(file), "%s/tmpl@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=dep\n[Service]\nExecStart=%s %%i\n"
                   "Environment=CTX_ENV=handler\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n",
                   resolve_helper(helper, sizeof(helper)));
    CHECK(write_file(file, text) == 0);
    if (nx_manager_load_dir(&mgr, units, &diag) != NX_OK) {
        (void)fprintf(stderr, "diag: %s\n", nx_unit_diag_message(&diag));
        return 1;
    }

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    {
        nx_activation_packet pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = NX_ACTIVATION_CONNECTION;
        pkt.layout = NX_FD_LAYOUT_SYSTEMD;
        pkt.max_handlers = 4;
        pkt.fds[0] = sv[0];
        pkt.fd_count = 1;
        (void)snprintf(pkt.service, sizeof(pkt.service), "tmpl@");
        (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
        (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
        CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    }
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(nx_manager_instance_name(&mgr, 0, name, sizeof(name)));
    CHECK(strncmp(name, "tmpl@", 5) == 0);
    CHECK(strchr(name, '%') == NULL);
    CHECK(strlen(name) > strlen(".service"));
    CHECK(strcmp(name + strlen(name) - strlen(".service"), ".service") == 0);
    CHECK(nx_manager_instance_state(&mgr, name) == NX_SERVICE_RUNNING);
    CHECK(access(root, F_OK) == 0);

    (void)snprintf(file, sizeof(file), "%s/dep.txt", root);
    for (i = 0; i < 100 && access(file, F_OK) != 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nanosleep(&ts, NULL);
        (void)nx_manager_poll(&mgr, 0);
    }
    CHECK(access(file, F_OK) == 0);

    (void)snprintf(log_path, sizeof(log_path), "%s/%s.log", logs, name);
    if (write(sv[1], "ping", 4) != 4) {
        FILE *lf = fopen(log_path, "r");
        if (lf != NULL) {
            while (fgets(buf, sizeof(buf), lf) != NULL) {
                (void)fprintf(stderr, "handler log: %s", buf);
            }
            (void)fclose(lf);
        }
        return 1;
    }
    CHECK(read(sv[1], buf, sizeof(buf)) == 4);
    CHECK(memcmp(buf, "ping", 4) == 0);

    for (i = 0; i < 100 && access(log_path, F_OK) != 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nanosleep(&ts, NULL);
        (void)nx_manager_poll(&mgr, 0);
    }
    CHECK(access(log_path, F_OK) == 0);
    {
        int found = 0;
        for (i = 0; i < 200 && !found; i++) {
            FILE *f = fopen(log_path, "r");
            if (f != NULL) {
                if (fgets(buf, sizeof(buf), f) != NULL &&
                    strstr(buf, "instance=") != NULL && strstr(buf, "ctx=handler") != NULL) {
                    found = 1;
                }
                (void)fclose(f);
            }
            if (!found) {
                struct timespec ts = {0, 5 * 1000 * 1000};
                (void)nanosleep(&ts, NULL);
            }
        }
        CHECK(found);
    }
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    close(sv[1]);

    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    (void)snprintf(file, sizeof(file), "%s/again@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/true\nRestart=always\nRestartSec=1\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n");
    CHECK(write_file(file, text) == 0);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    (void)setenv("NX_CONN_EXIT", "1", 1);
    {
        nx_activation_packet pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = NX_ACTIVATION_CONNECTION;
        pkt.layout = NX_FD_LAYOUT_SYSTEMD;
        pkt.max_handlers = 4;
        pkt.fds[0] = sv[0];
        pkt.fd_count = 1;
        (void)snprintf(pkt.service, sizeof(pkt.service), "again@");
        (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
        (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
        CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    }
    (void)unsetenv("NX_CONN_EXIT");
    CHECK(nx_manager_instance_count(&mgr) == 1);
    (void)sleep(2);
    (void)nx_manager_poll(&mgr, 0);
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(nx_manager_instance_name(&mgr, 0, name, sizeof(name)));
    CHECK(nx_manager_instance_state(&mgr, name) == NX_SERVICE_FAILED);
    CHECK(mgr.instances[0].restart_pending);
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    close(sv[1]);

    (void)snprintf(file, sizeof(file), "%s/broken@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=ghost\n[Service]\nExecStart=/bin/true\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n");
    CHECK(write_file(file, text) == 0);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    {
        nx_activation_packet pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = NX_ACTIVATION_CONNECTION;
        pkt.layout = NX_FD_LAYOUT_SYSTEMD;
        pkt.max_handlers = 4;
        pkt.fds[0] = sv[0];
        pkt.fd_count = 1;
        (void)snprintf(pkt.service, sizeof(pkt.service), "broken@");
        (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
        (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
        CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_ERR_NOT_FOUND);
    }
    CHECK(nx_manager_instance_count(&mgr) == 0);
    CHECK(strstr(nx_manager_error_message(&mgr), "ghost") != NULL);
    close(sv[1]);

    (void)snprintf(file, sizeof(file), "%s/limit@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=%s %%i\nRestart=always\nRestartSec=1\n"
                   "StartLimitBurst=2\nStartLimitIntervalSec=20\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n",
                   resolve_helper(helper, sizeof(helper)));
    CHECK(write_file(file, text) == 0);
    CHECK(nx_manager_load_dir(&mgr, units, &diag) == NX_OK);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    (void)setenv("NX_CONN_EXIT", "1", 1);
    {
        nx_activation_packet pkt;
        memset(&pkt, 0, sizeof(pkt));
        pkt.kind = NX_ACTIVATION_CONNECTION;
        pkt.layout = NX_FD_LAYOUT_SYSTEMD;
        pkt.max_handlers = 4;
        pkt.fds[0] = sv[0];
        pkt.fd_count = 1;
        (void)snprintf(pkt.service, sizeof(pkt.service), "limit@");
        (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "cn");
        (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
        CHECK(nx_manager_start_activation(&mgr, &pkt) == NX_OK);
    }
    for (i = 0; i < 400 && nx_manager_instance_count(&mgr) > 0; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    (void)unsetenv("NX_CONN_EXIT");
    CHECK(nx_manager_instance_count(&mgr) == 0);
    CHECK(strstr(nx_manager_error_message(&mgr), "start limit") != NULL);
    close(sv[1]);
    if (check_leader_exit_group_supervised() != 0) {
        return 1;
    }
    if (check_handler_kill_failure_retries() != 0) {
        return 1;
    }
    if (check_handler_external_reap_identity_lost() != 0) {
        return 1;
    }
    nx_proc_set_cgroup_root("");
    if (check_handler_scan_race_keeps_resources() != 0) {
        return 1;
    }
    nx_proc_set_cgroup_root(NULL);
    (void)printf("connection template checks passed\n");
    return 0;
}
