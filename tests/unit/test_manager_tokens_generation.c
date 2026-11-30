#define _POSIX_C_SOURCE 200809L

#include "manager_tokens_test_util.h"

static void test_old_generation_terminal_updates_retired_summary(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref old_prod;
    nx_timer_producer_ref new_prod;
    nx_start_request_token token;
    nx_start_request_result result;
    nx_start_request_status status;

    if (!nx_tmp_make(root, sizeof(root), "mgr-oldgen")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:oldgen", &old_prod),
                 NX_OK);
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &old_prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    /* The old Job is still in flight. Close its generation, then immediately
     * register the same key again. The old Job terminal must account into the
     * retired summary without moving the new generation watermark. */
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &old_prod, 1), NX_OK);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:oldgen", &new_prod),
                 NX_OK);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_STALE);

    drain_jobs(&mgr);
    NX_CHECK(mgr.timer_producers[0].retired_summary.abandoned >= 1);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.succeeded, 1);
    NX_CHECK_INT(mgr.timer_producers[0].summary.created, 0);
    NX_CHECK_INT(mgr.timer_producers[0].summary.succeeded, 0);
    NX_CHECK_INT(mgr.timer_producers[0].retired_through, 0);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void test_summary_counters_saturate(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_timer_producer_ref fresh;
    nx_start_request_token token;
    nx_start_request_result result;

    if (!nx_tmp_make(root, sizeof(root), "mgr-saturate")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:sat", &prod), NX_OK);
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    mgr.timer_producers[0].summary.succeeded = UINT64_MAX;
    mgr.timer_producers[0].retired_summary.succeeded = 1;
    drain_jobs(&mgr);
    NX_CHECK_INT(mgr.timer_producers[0].summary.succeeded, UINT64_MAX);

    mgr.timer_producers[0].summary.created = UINT64_MAX;
    mgr.timer_producers[0].retired_summary.created = 1;
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &prod, 1), NX_OK);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:sat", &fresh), NX_OK);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.created, UINT64_MAX);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.succeeded, UINT64_MAX);
    NX_CHECK_INT(mgr.timer_producers[0].summary.created, 0);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_multi_generation_retired_summary_isolated(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref a;
    nx_timer_producer_ref b;
    nx_timer_producer_ref c;
    nx_start_request_token ta;
    nx_start_request_token tb;
    nx_start_request_result result;
    const char *body = "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                       "TimeoutStopSec=1\nRestart=no\n";
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "mgr-multigen")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "a.service", body));
    NX_CHECK(nx_tmp_write(root, "b.service", body));
    NX_CHECK(nx_tmp_write(root, "c.service", body));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:multi", &a), NX_OK);
    memset(&ta, 0, sizeof(ta));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &a, "a", NX_ACTIVATION_TIMER,
                                          &ta, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &a, 1), NX_OK);

    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:multi", &b), NX_OK);
    memset(&tb, 0, sizeof(tb));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &b, "b", NX_ACTIVATION_TIMER,
                                          &tb, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &b, 1), NX_OK);

    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:multi", &c), NX_OK);
    drain_jobs(&mgr);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.created, 2);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.abandoned, 2);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.succeeded, 2);
    NX_CHECK_INT(mgr.timer_producers[0].retired_summary.retired, 2);
    NX_CHECK_INT(mgr.timer_producers[0].summary.created, 0);
    NX_CHECK_INT(mgr.timer_producers[0].summary.succeeded, 0);
    NX_CHECK_INT(mgr.timer_producers[0].retired_through, 0);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    test_old_generation_terminal_updates_retired_summary();
    test_summary_counters_saturate();
    test_multi_generation_retired_summary_isolated();
    if (nx_test_failures != 0) {
        fprintf(stderr, "%d/%d checks failed\n", nx_test_failures, nx_test_checks);
        return 1;
    }
    printf("%d checks passed\n", nx_test_checks);
    return 0;
}
