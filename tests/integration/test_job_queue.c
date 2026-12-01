#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"

static uint64_t now_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool poll_until(nx_manager *mgr, const char *name, nx_service_state want, unsigned ms)
{
    uint64_t deadline = now_ms() + ms;

    while (now_ms() < deadline) {
        (void)nx_manager_poll(mgr, 5);
        if (nx_manager_state(mgr, name) == want) {
            return true;
        }
    }
    return nx_manager_state(mgr, name) == want;
}

static void nx_test_async_scripted_does_not_block(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    uint64_t begin;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "job-script")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "setup.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 0.8'\nTimeoutStartSec=4\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);

    begin = now_ms();
    NX_CHECK_INT(nx_manager_start_async(&mgr, "setup", NX_ACTIVATION_EXPLICIT), NX_OK);
    elapsed = now_ms() - begin;
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 1);
    NX_CHECK(elapsed < 200);

    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_STARTING);
    NX_CHECK(poll_until(&mgr, "setup", NX_SERVICE_RUNNING, 4000));
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Dependent processes wait for a scripted unit's readiness instead of being
 * started against a merely STARTING transaction. */
static void nx_test_dependency_waits_for_scripted(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    uint64_t begin;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "job-order")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "prepare.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 0.8'\nTimeoutStartSec=4\n"));
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Unit]\nRequires=prepare\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);

    begin = now_ms();
    NX_CHECK_INT(nx_manager_start_async(&mgr, "app", NX_ACTIVATION_EXPLICIT), NX_OK);
    elapsed = now_ms() - begin;
    NX_CHECK(elapsed < 200);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "prepare"), NX_SERVICE_STARTING);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_STOPPED);
    NX_CHECK(poll_until(&mgr, "prepare", NX_SERVICE_RUNNING, 4000));
    NX_CHECK(poll_until(&mgr, "app", NX_SERVICE_RUNNING, 4000));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A stop request returns with a queued job; STOPPING is advanced by polls. */
static void nx_test_async_stop_does_not_block(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    uint64_t begin;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "job-stop")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);

    begin = now_ms();
    NX_CHECK_INT(nx_manager_stop_async(&mgr, "app"), NX_OK);
    elapsed = now_ms() - begin;
    NX_CHECK(elapsed < 200);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 1);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_STOPPING);
    NX_CHECK(poll_until(&mgr, "app", NX_SERVICE_STOPPED, 4000));
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Reload must not discard a live child or replace its supervision record.
 * Once shutdown has fully released the old lifetime, loading the directory
 * again is safe and creates a fresh manager incarnation. */
static void nx_test_reload_rejects_live_manager(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_service *svc;
    pid_t pid;

    if (!nx_tmp_make(root, sizeof(root), "job-reload-guard")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    svc = nx_manager_find(&mgr, "app");
    NX_CHECK(svc != NULL);
    if (svc == NULL) {
        (void)nx_manager_shutdown(&mgr);
        return;
    }
    pid = svc->proc.pid;
    NX_CHECK(pid > 0);

    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_RUNNING);
    NX_CHECK(nx_manager_owns_pid(&mgr, pid));
    NX_CHECK_INT(nx_manager_find(&mgr, "app")->proc.pid, pid);

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_count(&mgr), 1);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Repeated start requests merge into the existing start job. */
static void nx_test_duplicate_start_merges(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "job-merge")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "setup.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 0.8'\nTimeoutStartSec=4\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "setup", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "setup", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 1);
    NX_CHECK(poll_until(&mgr, "setup", NX_SERVICE_RUNNING, 4000));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Stop during scripted STARTING is recorded and applied after readiness. */
static void nx_test_stop_queued_behind_scripted_start(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "job-stopqueue")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "setup.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 0.6'\nTimeoutStartSec=4\n"
                          "ExecStop=/bin/true\nTimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "setup", NX_ACTIVATION_EXPLICIT), NX_OK);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_STARTING);
    NX_CHECK_INT(nx_manager_stop_async(&mgr, "setup"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_STARTING);
    NX_CHECK(poll_until(&mgr, "setup", NX_SERVICE_STOPPED, 5000));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Start during STOPPING is queued, not rejected as a stale process owner. */
static void nx_test_start_queued_behind_stop(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "job-startqueue")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_stop_async(&mgr, "app"), NX_OK);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_STOPPING);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "app", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK(poll_until(&mgr, "app", NX_SERVICE_RUNNING, 5000));
    NX_CHECK_INT(nx_manager_stop(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Stop immediately after an async start, before the start job is stepped.
 * The stop must queue behind the start instead of becoming a STOPPED no-op. */
static void nx_test_stop_behind_queued_start(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "job-stopstart")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "app", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK_INT(nx_manager_stop_async(&mgr, "app"), NX_OK);
    NX_CHECK(poll_until(&mgr, "app", NX_SERVICE_RUNNING, 3000));
    NX_CHECK(poll_until(&mgr, "app", NX_SERVICE_STOPPED, 5000));
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* The synchronous wait budget is derived from the unit timeout, not a fixed
 * 120 s wall clock that can expire while a legal TimeoutStartSec=300 job is
 * still progressing. */
static void nx_test_wait_budget_follows_unit_timeout(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "job-budget")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "setup.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/true\nTimeoutStartSec=300\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "setup", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK(nx_manager_job_wait_ms(&mgr) >= 300000u);
    NX_CHECK(nx_manager_service_busy(&mgr, "setup"));
    NX_CHECK(poll_until(&mgr, "setup", NX_SERVICE_RUNNING, 3000));
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK(!nx_manager_service_busy(&mgr, "setup"));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static const nx_job *find_stop_job(const nx_manager *mgr, const char *name)
{
    size_t i;

    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];
        if (job->active && !job->done && job->kind == NX_JOB_STOP &&
            strcmp(job->target, name) == 0) {
            return job;
        }
    }
    return NULL;
}

/* A later release request must upgrade an already queued stop instead of
 * being dropped as a duplicate. */
static void nx_test_duplicate_stop_upgrades_release(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    const nx_job *job;

    if (!nx_tmp_make(root, sizeof(root), "job-stoprelease")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_mgr_stop_with_release_async(&mgr, "app", false), NX_OK);
    job = find_stop_job(&mgr, "app");
    NX_REQUIRE(job != NULL);
    NX_CHECK(!job->release);
    NX_CHECK_INT(nx_mgr_stop_with_release_async(&mgr, "app", true), NX_OK);
    job = find_stop_job(&mgr, "app");
    NX_REQUIRE(job != NULL);
    NX_CHECK(job->release);
    NX_CHECK_INT(nx_mgr_stop_with_release_async(&mgr, "app", false), NX_OK);
    job = find_stop_job(&mgr, "app");
    NX_REQUIRE(job != NULL);
    NX_CHECK(job->release);
    NX_REQUIRE(nx_mgr_find_service(&mgr, "app") != NULL);
    NX_CHECK(nx_mgr_find_service(&mgr, "app")->release_pending);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 1);
    NX_CHECK(poll_until(&mgr, "app", NX_SERVICE_STOPPED, 5000));
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_start_all_job_full_does_not_claim_units(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_service *svc;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "allfull")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_mgr_find_service(&mgr, "app");
    NX_REQUIRE(svc != NULL);
    for (i = 0; i < NX_JOB_MAX; i++) {
        mgr.jobs[i].active = true;
    }
    NX_CHECK_INT(nx_manager_start_all(&mgr), NX_ERR_CONFLICT);
    NX_CHECK(!svc->explicit_active);
    NX_CHECK(!svc->start_queued);
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STOPPED);
    for (i = 0; i < NX_JOB_MAX; i++) {
        mgr.jobs[i].active = false;
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_stop_all_job_full_preserves_state(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_service *svc;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "stopfull")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_mgr_find_service(&mgr, "app");
    NX_REQUIRE(svc != NULL);
    svc->explicit_active = true;
    svc->release_pending = false;
    svc->start_queued = true;
    (void)snprintf(svc->restart_after, sizeof(svc->restart_after), "parent");
    nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
    for (i = 0; i < NX_JOB_MAX; i++) {
        mgr.jobs[i].active = true;
    }
    NX_CHECK_INT(nx_mgr_stop_with_release_async(&mgr, "app", true), NX_ERR_CONFLICT);
    NX_CHECK(svc->explicit_active);
    NX_CHECK(!svc->release_pending);
    NX_CHECK(svc->start_queued);
    NX_CHECK_STR(svc->restart_after, "parent");
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STARTED);
    for (i = 0; i < NX_JOB_MAX; i++) {
        mgr.jobs[i].active = false;
    }
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A synchronous start/stop must only wait for the job that covers its own
 * target. Unrelated slow jobs are advanced by poll but must not extend the
 * synchronous budget or turn a completed operation into a timeout. */
static void nx_test_sync_wait_is_target_scoped(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    uint64_t begin;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "job-target-wait")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "slow.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 5'\nTimeoutStartSec=6\n"));
    NX_CHECK(nx_tmp_write(root, "fast.service",
                          "[Service]\nExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "late.service",
                          "[Service]\nExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "fast"), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "slow", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 1);

    begin = now_ms();
    NX_CHECK_INT(nx_manager_start(&mgr, "late"), NX_OK);
    elapsed = now_ms() - begin;
    NX_CHECK_INT(nx_manager_state(&mgr, "late"), NX_SERVICE_RUNNING);
    NX_CHECK(elapsed < 1200);

    begin = now_ms();
    NX_CHECK_INT(nx_manager_stop(&mgr, "late"), NX_OK);
    elapsed = now_ms() - begin;
    NX_CHECK_INT(nx_manager_state(&mgr, "late"), NX_SERVICE_STOPPED);
    NX_CHECK(elapsed < 1200);
    NX_CHECK_INT(nx_manager_stop_async(&mgr, "slow"), NX_OK);
    NX_CHECK(poll_until(&mgr, "slow", NX_SERVICE_STOPPED, 8000));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A wait-budget timeout is an observation deadline, not a cancellation.
 * The job must stay active and later poll must finish it. */
static void nx_test_wait_timeout_keeps_job_alive(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "job-wait-timeout")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "slow.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 1'\nTimeoutStartSec=3\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "slow", NX_ACTIVATION_EXPLICIT), NX_OK);
    NX_CHECK_INT(nx_mgr_wait_jobs(&mgr, 100), NX_ERR_TIMEOUT);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 1);
    NX_CHECK_INT(nx_manager_state(&mgr, "slow"), NX_SERVICE_STARTING);
    NX_CHECK(poll_until(&mgr, "slow", NX_SERVICE_RUNNING, 3000));
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_async_scripted_does_not_block);
    NX_RUN(nx_test_dependency_waits_for_scripted);
    NX_RUN(nx_test_async_stop_does_not_block);
    NX_RUN(nx_test_duplicate_start_merges);
    NX_RUN(nx_test_reload_rejects_live_manager);
    NX_RUN(nx_test_stop_queued_behind_scripted_start);
    NX_RUN(nx_test_start_queued_behind_stop);
    NX_RUN(nx_test_stop_behind_queued_start);
    NX_RUN(nx_test_wait_budget_follows_unit_timeout);
    NX_RUN(nx_test_duplicate_stop_upgrades_release);
    NX_RUN(nx_test_start_all_job_full_does_not_claim_units);
    NX_RUN(nx_test_stop_all_job_full_preserves_state);
    NX_RUN(nx_test_sync_wait_is_target_scoped);
    NX_RUN(nx_test_wait_timeout_keeps_job_alive);
    NX_TEST_END();
}
