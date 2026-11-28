#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int count_lines(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[32];
    int count = 0;

    if (f == NULL) {
        return 0;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        count++;
    }
    (void)fclose(f);
    return count;
}

static int load_units(nx_manager *mgr, const char *root, const char *app_body,
                      const char *dep_body, nx_unit_diag *diag)
{
    char app[1024];
    char dep[1024];

    (void)snprintf(app, sizeof(app), "[Unit]\nRequires=dep\n[Service]\n%s", app_body);
    (void)snprintf(dep, sizeof(dep), "[Service]\n%s", dep_body);
    if (!nx_tmp_write(root, "app.service", app) || !nx_tmp_write(root, "dep.service", dep)) {
        return 0;
    }
    return nx_manager_load_dir(mgr, root, diag) == NX_OK;
}

static int reason_contains(const nx_service *svc, const char *needle)
{
    char reason[NX_LIFECYCLE_REASON_MAX];

    return nx_lifecycle_reason(&svc->life, reason, sizeof(reason)) &&
           strstr(reason, needle) != NULL;
}

static void nx_test_restart_canceled_by_dependency_failure(void)
{
    char root[256];
    char marker[320];
    char app[512];
    char dep[512];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *app_svc;
    nx_service *dep_svc;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "restartdep")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/run.log", root);
    (void)snprintf(app, sizeof(app),
                   "ExecStart=/bin/sh -c 'echo run >> %s; exit 1'\n"
                   "Restart=always\nRestartSec=2\nTimeoutStartSec=2\nTimeoutStopSec=2\n",
                   marker);
    (void)snprintf(dep, sizeof(dep),
                   "ExecStart=/bin/sh -c 'sleep 0.5; exit 7'\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n");
    nx_manager_init(&mgr);
    NX_CHECK(load_units(&mgr, root, app, dep, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    app_svc = nx_manager_find(&mgr, "app");
    dep_svc = nx_manager_find(&mgr, "dep");
    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&app_svc->life) == NX_SERVICE_FAILED &&
            !app_svc->restart_pending && reason_contains(app_svc, "restart canceled")) {
            break;
        }
        sleep_ms(10);
    }
    NX_CHECK_INT(nx_lifecycle_state(&dep_svc->life), NX_SERVICE_FAILED);
    NX_CHECK(!app_svc->restart_pending);
    NX_CHECK(reason_contains(app_svc, "restart canceled"));
    NX_CHECK_INT(count_lines(marker), 1);
    for (i = 0; i < 250; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(10);
    }
    NX_CHECK_INT(count_lines(marker), 1);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_restart_uses_dependency_plan(void)
{
    char root[256];
    char marker[320];
    char app[512];
    nx_manager mgr;
    nx_unit_diag diag;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "restartok")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/run.log", root);
    (void)snprintf(app, sizeof(app),
                   "ExecStart=/bin/sh -c 'echo run >> %s; exit 1'\n"
                   "Restart=always\nRestartSec=1\nTimeoutStartSec=2\nTimeoutStopSec=2\n",
                   marker);
    nx_manager_init(&mgr);
    NX_CHECK(load_units(&mgr, root, app,
                        "ExecStart=/bin/sleep 30\nTimeoutStartSec=2\nTimeoutStopSec=2\n",
                        &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    for (i = 0; i < 400 && count_lines(marker) < 2; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(10);
    }
    NX_CHECK(count_lines(marker) >= 2);
    NX_CHECK_INT(nx_manager_state(&mgr, "dep"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_restart_waits_for_dependency_deadline(void)
{
    char root[160];
    char alog[200];
    char blog[200];
    char app[1024];
    char dep[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *app_svc;
    nx_service *dep_svc;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "restartwait")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(alog, sizeof(alog), "%s/app.log", root);
    (void)snprintf(blog, sizeof(blog), "%s/dep.log", root);
    (void)snprintf(app, sizeof(app),
                   "ExecStart=/bin/sh -c 'echo app >> %s; "
                   "if [ $(wc -l < %s) -eq 1 ]; then exit 1; fi; sleep 30'\n"
                   "Restart=always\nRestartSec=1\nStartLimitBurst=10\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n",
                   alog, alog);
    (void)snprintf(dep, sizeof(dep),
                   "ExecStart=/bin/sh -c 'echo dep >> %s; "
                   "if [ $(wc -l < %s) -eq 1 ]; then exit 7; fi; sleep 30'\n"
                   "Restart=always\nRestartSec=3\nStartLimitBurst=10\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n",
                   blog, blog);
    nx_manager_init(&mgr);
    NX_CHECK(load_units(&mgr, root, app, dep, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    app_svc = nx_manager_find(&mgr, "app");
    dep_svc = nx_manager_find(&mgr, "dep");
    for (i = 0; i < 150; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(10);
    }
    NX_CHECK_INT(count_lines(alog), 1);
    NX_CHECK_INT(count_lines(blog), 1);
    NX_CHECK_INT(nx_lifecycle_state(&app_svc->life), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_lifecycle_state(&dep_svc->life), NX_SERVICE_FAILED);
    NX_CHECK(app_svc->restart_pending);
    NX_CHECK(dep_svc->restart_pending);
    NX_CHECK(reason_contains(app_svc, "restart waiting"));
    NX_CHECK_INT(app_svc->restart_count, 1);
    NX_CHECK_INT(dep_svc->restart_count, 1);
    for (i = 0; i < 500; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&app_svc->life) == NX_SERVICE_RUNNING &&
            nx_lifecycle_state(&dep_svc->life) == NX_SERVICE_RUNNING &&
            count_lines(alog) >= 2 && count_lines(blog) >= 2) {
            break;
        }
        sleep_ms(10);
    }
    NX_CHECK_INT(nx_lifecycle_state(&dep_svc->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_state(&app_svc->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(count_lines(alog), 2);
    NX_CHECK_INT(count_lines(blog), 2);
    NX_CHECK_INT(dep_svc->restart_count, 1);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_restart_canceled_when_dependency_budget_exhausts(void)
{
    char root[256];
    char marker[320];
    char app[512];
    char dep[512];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *app_svc;
    nx_service *dep_svc;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "restartbudget")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/run.log", root);
    (void)snprintf(app, sizeof(app),
                   "ExecStart=/bin/sh -c 'echo run >> %s; exit 1'\n"
                   "Restart=always\nRestartSec=1\nStartLimitBurst=10\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n",
                   marker);
    (void)snprintf(dep, sizeof(dep),
                   "ExecStart=/bin/sh -c 'exit 7'\n"
                   "Restart=always\nRestartSec=2\nStartLimitBurst=1\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n");
    nx_manager_init(&mgr);
    NX_CHECK(load_units(&mgr, root, app, dep, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    app_svc = nx_manager_find(&mgr, "app");
    dep_svc = nx_manager_find(&mgr, "dep");
    for (i = 0; i < 140; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(10);
    }
    NX_CHECK(app_svc->restart_pending);
    NX_CHECK(dep_svc->restart_pending);
    NX_CHECK(reason_contains(app_svc, "restart waiting"));
    NX_CHECK_INT(app_svc->restart_count, 1);
    NX_CHECK_INT(dep_svc->restart_count, 1);
    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (!app_svc->restart_pending && reason_contains(app_svc, "restart canceled")) {
            break;
        }
        sleep_ms(10);
    }
    NX_CHECK(!app_svc->restart_pending);
    NX_CHECK(reason_contains(app_svc, "required service failed") ||
             reason_contains(app_svc, "restart canceled"));
    NX_CHECK_INT(count_lines(marker), 1);
    NX_CHECK_INT(app_svc->restart_count, 1);
    NX_CHECK_INT(dep_svc->restart_count, 2);
    NX_CHECK_INT(nx_lifecycle_state(&dep_svc->life), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static int load_chain_units(nx_manager *mgr, const char *root, const char *a,
                            const char *b, const char *c, nx_unit_diag *diag)
{
    char body[2048];

    (void)snprintf(body, sizeof(body), "[Unit]\nRequires=b\n[Service]\n%s", a);
    if (!nx_tmp_write(root, "app.service", body)) {
        return 0;
    }
    (void)snprintf(body, sizeof(body), "[Unit]\nRequires=dep\n[Service]\n%s", b);
    if (!nx_tmp_write(root, "b.service", body)) {
        return 0;
    }
    (void)snprintf(body, sizeof(body), "[Service]\n%s", c);
    if (!nx_tmp_write(root, "dep.service", body)) {
        return 0;
    }
    return nx_manager_load_dir(mgr, root, diag) == NX_OK;
}

static void nx_test_chain_waits_for_each_dependency_deadline(void)
{
    char root[160];
    char alog[200], blog[200], clog[200];
    char a[1024], b[1024], c[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *as;
    nx_service *bs;
    nx_service *cs;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "restartchain")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(alog, sizeof(alog), "%s/a.log", root);
    (void)snprintf(blog, sizeof(blog), "%s/b.log", root);
    (void)snprintf(clog, sizeof(clog), "%s/c.log", root);
    (void)snprintf(a, sizeof(a),
                   "ExecStart=/bin/sh -c 'echo a >> %s; "
                   "if [ $(wc -l < %s) -eq 1 ]; then exit 1; fi; sleep 30'\n"
                   "Restart=always\nRestartSec=2\nStartLimitBurst=10\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n", alog, alog);
    (void)snprintf(b, sizeof(b),
                   "ExecStart=/bin/sh -c 'echo b >> %s; "
                   "if [ $(wc -l < %s) -eq 1 ]; then exit 7; fi; sleep 30'\n"
                   "Restart=always\nRestartSec=1\nStartLimitBurst=10\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n", blog, blog);
    (void)snprintf(c, sizeof(c),
                   "ExecStart=/bin/sh -c 'echo c >> %s; "
                   "if [ $(wc -l < %s) -eq 1 ]; then exit 7; fi; sleep 30'\n"
                   "Restart=always\nRestartSec=3\nStartLimitBurst=10\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n", clog, clog);
    nx_manager_init(&mgr);
    NX_CHECK(load_chain_units(&mgr, root, a, b, c, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    as = nx_manager_find(&mgr, "app");
    bs = nx_manager_find(&mgr, "b");
    cs = nx_manager_find(&mgr, "dep");
    for (i = 0; i < 250; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(10);
    }
    NX_CHECK_INT(count_lines(alog), 1);
    NX_CHECK_INT(count_lines(blog), 1);
    NX_CHECK_INT(count_lines(clog), 1);
    NX_CHECK(as->restart_pending);
    NX_CHECK(bs->restart_pending);
    NX_CHECK(cs->restart_pending);
    NX_CHECK(reason_contains(as, "restart waiting"));
    NX_CHECK(reason_contains(bs, "restart waiting"));
    NX_CHECK_INT(as->restart_count, 1);
    NX_CHECK_INT(bs->restart_count, 1);
    NX_CHECK_INT(cs->restart_count, 1);
    for (i = 0; i < 700; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&as->life) == NX_SERVICE_RUNNING &&
            nx_lifecycle_state(&bs->life) == NX_SERVICE_RUNNING &&
            nx_lifecycle_state(&cs->life) == NX_SERVICE_RUNNING &&
            count_lines(alog) >= 2 && count_lines(blog) >= 2 && count_lines(clog) >= 2) {
            break;
        }
        sleep_ms(10);
    }
    NX_CHECK_INT(nx_lifecycle_state(&cs->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_state(&bs->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_state(&as->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(count_lines(alog), 2);
    NX_CHECK_INT(count_lines(blog), 2);
    NX_CHECK_INT(count_lines(clog), 2);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_restart_canceled_by_dependency_failure);
    NX_RUN(nx_test_restart_uses_dependency_plan);
    NX_RUN(nx_test_restart_waits_for_dependency_deadline);
    NX_RUN(nx_test_restart_canceled_when_dependency_budget_exhausts);
    NX_RUN(nx_test_chain_waits_for_each_dependency_deadline);
    NX_TEST_END();
}
