#ifndef NEXORA_TEST_MANAGER_TOKENS_UTIL_H
#define NEXORA_TEST_MANAGER_TOKENS_UTIL_H

#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>

#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"

static void load_one(nx_manager *mgr, const char *root)
{
    nx_unit_diag diag;
    char body[512];
    int err;

    snprintf(body, sizeof(body),
             "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n");
    NX_CHECK(nx_tmp_write(root, "a.service", body));
    NX_CHECK_INT(nx_manager_load_dir(mgr, root, &diag), NX_OK);
    err = (int)nx_manager_count(mgr);
    NX_CHECK_INT(err > 0, 1);
}

static void drain_jobs(nx_manager *mgr)
{
    unsigned guard = 0;
    while (nx_manager_job_count(mgr) > 0 && guard++ < 4000) {
        (void)nx_manager_poll(mgr, 0);
    }
    NX_CHECK(nx_manager_job_count(mgr) == 0);
}

#endif
