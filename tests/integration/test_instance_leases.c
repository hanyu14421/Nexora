#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"

static bool wait_instance_count(nx_manager *mgr, size_t want)
{
    size_t i;

    for (i = 0; i < 600; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_manager_instance_count(mgr) == want && nx_manager_job_count(mgr) == 0) {
            return true;
        }
        {
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return nx_manager_instance_count(mgr) == want && nx_manager_job_count(mgr) == 0;
}

static bool touch_file(const char *path)
{
    FILE *f = fopen(path, "w");

    if (f == NULL) {
        return false;
    }
    (void)fclose(f);
    return true;
}

static nx_error start_packet_with_log(nx_manager *mgr, const char *service, const char *log_dir,
                                      int *peer)
{
    nx_activation_packet pkt;
    int sv[2];

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return NX_ERR_IO;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 2;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "%s", service);
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "conn");
    if (log_dir != NULL) {
        (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%s", log_dir);
    }
    *peer = sv[1];
    return nx_manager_start_activation(mgr, &pkt);
}

static nx_error start_packet(nx_manager *mgr, const char *service, int *peer)
{
    return start_packet_with_log(mgr, service, NULL, peer);
}

static void write_handler(nx_manager *mgr, const char *root)
{
    char text[1024];
    nx_unit_diag diag;

    NX_CHECK(nx_tmp_write(root, "helper.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=helper\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'while [ ! -e %s/release-%%i ]; do sleep 0.05; done'\n"
                   "TimeoutStopSec=2\n", root);
    NX_CHECK(nx_tmp_write(root, "handler@.service", text));
    NX_CHECK_INT(nx_manager_load_dir(mgr, root, &diag), NX_OK);
}

/* Two concurrent Accept=yes handlers share one implicit helper. The first
 * handler exiting must release only its own lease; the second release is what
 * allows the helper to stop. */
static void nx_test_shared_instance_lease(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    int peer1 = -1;
    int peer2 = -1;

    if (!nx_tmp_make(root, sizeof(root), "instancelease")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_handler(&mgr, root);
    NX_CHECK_INT(start_packet(&mgr, "handler@", &peer1), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "handler@", &peer2), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 2);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "helper"), 2);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 1));
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "helper"), 1);

    (void)snprintf(release, sizeof(release), "%s/release-2", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "helper"), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer1);
    close(peer2);
}

/* An explicit start is a caller lease and must survive every transient
 * handler exit. */
static void nx_test_explicit_helper_survives(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "instanceexplicit")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_handler(&mgr, root);
    NX_CHECK_INT(nx_manager_start(&mgr, "helper"), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "handler@", &peer), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 1);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "helper"), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

/* The closure starts the helper, then handler log open fails. The unowned
 * dependency must be rolled back, not left running. */
static void nx_test_spawn_failure_releases_dependency(void)
{
    char root[256];
    nx_manager mgr;
    int peer = -1;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "instancefail")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_handler(&mgr, root);
    err = start_packet_with_log(&mgr, "handler@", "/nonexistent/nx-handler-logs", &peer);
    NX_CHECK_INT(err != NX_OK, true);
    if (peer >= 0) {
        close(peer);
    }
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "helper"), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Restart= keeps the instance slot and its dependency lease alive while the
 * handler waits to respawn. Only closing the slot releases the helper. */
static void nx_test_restart_keeps_lease(void)
{
    char root[256];
    char release[300];
    char text[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    int peer = -1;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "instancerestart")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "helper.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=helper\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'while [ ! -e %s/release-%%i ]; do sleep 0.05; done'\n"
                   "Restart=always\nRestartSec=1\nTimeoutStopSec=2\n", root);
    NX_CHECK(nx_tmp_write(root, "handler@.service", text));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "handler@", &peer), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 1);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    for (i = 0; i < 300; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        if (mgr.instances[0].restart_pending) {
            break;
        }
        (void)nanosleep(&ts, NULL);
    }
    NX_CHECK(mgr.instances[0].restart_pending);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 1);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);

    NX_CHECK_INT(nx_mgr_stop_instances(&mgr), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

/* Another service releasing its own dependency claim must not stop a helper
 * that a live transient instance still leases. */
static void nx_test_live_instance_blocks_release(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    nx_unit_diag diag;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "instanceblock")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_handler(&mgr, root);
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Unit]\nRequires=helper\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "handler@", &peer), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 1);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);

    /* app's own claim goes away; the handler's lease must keep helper up. */
    NX_CHECK_INT(nx_manager_stop(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

/* Build handler -> middle -> helper. The plan therefore acquires helper and
 * middle before the handler; releasing in dependency order used to leave
 * helper running after middle had stopped. */
static bool deny_reload_reap(void)
{
    return false;
}

static void write_parallel_handler(nx_manager *mgr, const char *root)
{
    char text[1024];
    nx_unit_diag diag;

    NX_CHECK(nx_tmp_write(root, "b.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "a.service",
                          "[Unit]\nRequires=b\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "d.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "c.service",
                          "[Unit]\nRequires=d\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=a\nRequires=c\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'while [ ! -e %s/release-%%i ]; do sleep 0.05; done'\n"
                   "TimeoutStopSec=2\n", root);
    NX_CHECK(nx_tmp_write(root, "parallel@.service", text));
    NX_CHECK_INT(nx_manager_load_dir(mgr, root, &diag), NX_OK);
}

static void dump_release_state(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        fprintf(stderr,
                "[lease] %s state=%d proc=%d active=%d pid=%d signaled=%d "
                "kill=%d reload=%d release=%d deadline=%llu\n",
                svc->unit.name, (int)nx_lifecycle_state(&svc->life),
                svc->has_proc, svc->proc.active, (int)svc->proc.pid,
                svc->stop_signaled, svc->group_kill_sent, svc->reload_active,
                svc->release_pending, (unsigned long long)svc->stop_deadline_ms);
    }
    fprintf(stderr, "[lease] jobs=%zu\n", nx_manager_job_count(mgr));
    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];
        if (!job->active) {
            continue;
        }
        fprintf(stderr, "[lease] job[%zu] kind=%d done=%d target=%s pos=%zu count=%zu\n", i,
                (int)job->kind, job->done, job->target, job->stop_pos, job->stop_count);
    }
}

static bool wait_all_stopped(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < 1200; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_manager_state(mgr, "a") == NX_SERVICE_STOPPED &&
            nx_manager_state(mgr, "b") == NX_SERVICE_STOPPED &&
            nx_manager_state(mgr, "c") == NX_SERVICE_STOPPED &&
            nx_manager_state(mgr, "d") == NX_SERVICE_STOPPED) {
            return true;
        }
        {
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    dump_release_state(mgr);
    return false;
}

/* Two independent Requires branches under one handler. C's failed stop must
 * not orphan A/B merely because they sit earlier in the lease array; the
 * manager-level pending release has to reclaim every ownerless branch. */
static void nx_test_parallel_release_after_stop_failure(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    nx_service *c;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "instanceparallel")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_parallel_handler(&mgr, root);
    NX_CHECK_INT(start_packet(&mgr, "parallel@", &peer), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "a"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "b"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "c"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "d"), NX_SERVICE_RUNNING);

    c = nx_mgr_find_service(&mgr, "c");
    NX_CHECK(c != NULL);
    NX_CHECK_INT(nx_proc_spawn("/bin/true", &c->reload, 1000), NX_OK);
    c->reload_active = true;
    nx_mgr_set_reload_reap_hook(deny_reload_reap);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    /* The reload helper is still unreapable, so the target must be left in
     * STOPPING with a retry obligation rather than silently abandoned. */
    NX_CHECK_INT(nx_manager_state(&mgr, "c"), NX_SERVICE_STOPPING);

    nx_mgr_set_reload_reap_hook(NULL);
    c->reload_active = false;
    nx_proc_reap(&c->reload);
    NX_CHECK(wait_all_stopped(&mgr));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

/* The same failure path must not stop an explicitly activated tail unit. */
static void nx_test_parallel_explicit_tail_survives(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    nx_service *c;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "instanceparallelexplicit")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_parallel_handler(&mgr, root);
    NX_CHECK_INT(nx_manager_start(&mgr, "b"), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "parallel@", &peer), NX_OK);

    c = nx_mgr_find_service(&mgr, "c");
    NX_CHECK(c != NULL);
    NX_CHECK_INT(nx_proc_spawn("/bin/true", &c->reload, 1000), NX_OK);
    c->reload_active = true;
    nx_mgr_set_reload_reap_hook(deny_reload_reap);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "c"), NX_SERVICE_STOPPING);
    nx_mgr_set_reload_reap_hook(NULL);
    c->reload_active = false;
    nx_proc_reap(&c->reload);

    for (size_t i = 0; i < 1200; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_manager_state(&mgr, "a") == NX_SERVICE_STOPPED &&
            nx_manager_state(&mgr, "c") == NX_SERVICE_STOPPED &&
            nx_manager_state(&mgr, "d") == NX_SERVICE_STOPPED) {
            break;
        }
        {
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "a"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "c"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "d"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "b"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

static void write_chain_handler(nx_manager *mgr, const char *root)
{
    char text[1024];
    nx_unit_diag diag;

    NX_CHECK(nx_tmp_write(root, "helper.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "middle.service",
                          "[Unit]\nRequires=helper\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=middle\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'while [ ! -e %s/release-%%i ]; do sleep 0.05; done'\n"
                   "TimeoutStopSec=2\n", root);
    NX_CHECK(nx_tmp_write(root, "chain@.service", text));
    NX_CHECK_INT(nx_manager_load_dir(mgr, root, &diag), NX_OK);
}

/* A handler -> middle -> helper chain must drain completely when the last
 * instance exits; neither middle nor helper may become ownerless. */
static void nx_test_transitive_lease_chain(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "instancechain")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_chain_handler(&mgr, root);
    NX_CHECK_INT(start_packet(&mgr, "chain@", &peer), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "middle"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "middle"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

/* Two live instances share the same chain: the first release must leave both
 * middle and helper running; only the last release drains the chain. */
static void nx_test_shared_transitive_chain(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    int peer1 = -1;
    int peer2 = -1;

    if (!nx_tmp_make(root, sizeof(root), "instancechainshared")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_chain_handler(&mgr, root);
    NX_CHECK_INT(start_packet(&mgr, "chain@", &peer1), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "chain@", &peer2), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 2);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 1));
    NX_CHECK_INT(nx_manager_state(&mgr, "middle"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);

    (void)snprintf(release, sizeof(release), "%s/release-2", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "middle"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer1);
    close(peer2);
}

/* An explicitly started tail of the chain is a caller lease and must survive
 * instance teardown even though the middle unit stops. */
static void nx_test_explicit_tail_survives_chain(void)
{
    char root[256];
    char release[300];
    nx_manager mgr;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "instancechainexplicit")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    write_chain_handler(&mgr, root);
    NX_CHECK_INT(nx_manager_start(&mgr, "helper"), NX_OK);
    NX_CHECK_INT(start_packet(&mgr, "chain@", &peer), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "middle"), NX_SERVICE_RUNNING);

    (void)snprintf(release, sizeof(release), "%s/release-1", root);
    NX_CHECK(touch_file(release));
    NX_CHECK(wait_instance_count(&mgr, 0));
    NX_CHECK_INT(nx_manager_state(&mgr, "middle"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "helper"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    close(peer);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_shared_instance_lease);
    NX_RUN(nx_test_explicit_helper_survives);
    NX_RUN(nx_test_spawn_failure_releases_dependency);
    NX_RUN(nx_test_live_instance_blocks_release);
    NX_RUN(nx_test_restart_keeps_lease);
    NX_RUN(nx_test_transitive_lease_chain);
    NX_RUN(nx_test_shared_transitive_chain);
    NX_RUN(nx_test_explicit_tail_survives_chain);
    NX_RUN(nx_test_parallel_release_after_stop_failure);
    NX_RUN(nx_test_parallel_explicit_tail_survives);
    NX_TEST_END();
}
