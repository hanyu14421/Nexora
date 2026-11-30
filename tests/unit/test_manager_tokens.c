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

static void test_register_and_start_lifecycle(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_result result;
    nx_start_request_status status;
    nx_error task_result = NX_ERR_INTERNAL;

    if (!nx_tmp_make(root, sizeof(root), "mgr-token")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:a", &prod), NX_OK);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:a", &prod), NX_OK);
    NX_CHECK_INT(prod.producer_id > 0, 1);

    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result),
                 NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    NX_CHECK_INT(result.job_id > 0, 1);
    NX_CHECK_INT(token.request_seq > 0, 1);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, &task_result),
                 NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_PENDING);
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &token), NX_ERR_CONFLICT);

    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_state(&mgr, "a"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, &task_result),
                 NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_SUCCEEDED);
    NX_CHECK_INT(task_result, NX_OK);
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &token), NX_OK);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_ACKED);

    /* Retrying the same accepted token returns its stored result, never a
     * second job. */
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_ACKED);

    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_attach_and_already_running(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token first;
    nx_start_request_token second;
    nx_start_request_result first_result;
    nx_start_request_result second_result;
    nx_start_request_status status;

    if (!nx_tmp_make(root, sizeof(root), "mgr-attach")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:attach", &prod), NX_OK);
    memset(&first, 0, sizeof(first));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &first, &first_result),
                 NX_OK);
    NX_CHECK_INT(first_result.disposition, NX_START_CREATED);

    memset(&second, 0, sizeof(second));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &second, &second_result),
                 NX_OK);
    NX_CHECK_INT(second_result.disposition, NX_START_ATTACHED_TO_JOB);
    NX_CHECK_INT(second_result.job_id, first_result.job_id);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &second, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_SUCCEEDED);

    /* Once the job is gone, the next request is told the truth: the service is
     * already running, but no job owns this new token. */
    {
        nx_start_request_token third;
        nx_start_request_result third_result;
        memset(&third, 0, sizeof(third));
        NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                              &third, &third_result),
                     NX_OK);
        NX_CHECK_INT(third_result.disposition, NX_START_ALREADY_RUNNING_OTHER);
    }
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_close_batch_atomic_and_idempotent(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref a;
    nx_timer_producer_ref b;
    nx_timer_producer_ref bad;
    nx_timer_producer_ref refs[2];

    if (!nx_tmp_make(root, sizeof(root), "mgr-close")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:a", &a), NX_OK);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:b", &b), NX_OK);
    bad = b;
    bad.producer_incarnation++;
    refs[0] = a;
    refs[1] = bad;
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, refs, 2),
                 NX_ERR_INVALID_ARGUMENT);
    /* The first member must not have been closed by the failed batch. */
    {
        nx_start_request_token token;
        nx_start_request_result result;
        memset(&token, 0, sizeof(token));
        NX_CHECK_INT(nx_manager_start_request(&mgr, &a, "a", NX_ACTIVATION_TIMER,
                                              &token, &result),
                     NX_OK);
        NX_CHECK_INT(result.disposition, NX_START_CREATED);
        drain_jobs(&mgr);
        NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    }
    refs[0] = a;
    refs[1] = a;
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, refs, 2), NX_OK);
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, refs, 2), NX_OK);
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, NULL, 0), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_abandoned_token_retires_on_terminal(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_result result;
    nx_start_request_status status;

    if (!nx_tmp_make(root, sizeof(root), "mgr-abandon")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:abandon", &prod),
                 NX_OK);
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);

    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &prod, 1), NX_OK);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_ABANDONED);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_ACKED);

    /* A closed generation cannot be reused for a new start. */
    {
        nx_start_request_token stale;
        nx_start_request_result stale_result;
        memset(&stale, 0, sizeof(stale));
        NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                              &stale, &stale_result),
                     NX_ERR_NOT_FOUND);
    }
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_generation_isolates_old_tokens(void)
{
    nx_manager mgr;
    nx_timer_producer_ref old_ref;
    nx_timer_producer_ref new_ref;
    nx_timer_producer_ref refs[2];
    nx_start_request_token token;
    nx_start_request_status status;

    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:gen", &old_ref), NX_OK);
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &old_ref, 1), NX_OK);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:gen", &new_ref), NX_OK);
    NX_CHECK_INT(new_ref.producer_id, old_ref.producer_id);
    NX_CHECK_INT(new_ref.producer_incarnation != old_ref.producer_incarnation, true);

    memset(&token, 0, sizeof(token));
    token.producer = old_ref;
    token.request_seq = 99;
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_STALE);

    refs[0] = old_ref;
    refs[1] = new_ref;
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, refs, 2),
                 NX_ERR_INVALID_ARGUMENT);
    /* Batch failed before commit: the new generation remains usable. */
    {
        nx_start_request_token fresh;
        nx_start_request_result result;
        nx_start_request_status fresh_status;
        memset(&fresh, 0, sizeof(fresh));
        NX_CHECK_INT(nx_manager_start_request(&mgr, &new_ref, "missing",
                                              NX_ACTIVATION_TIMER, &fresh, &result),
                     NX_OK);
        NX_CHECK_INT(result.disposition, NX_START_REJECTED);
        NX_CHECK_INT(nx_manager_start_request_query(&mgr, &fresh, &fresh_status, NULL),
                     NX_OK);
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_job_slot_reuse(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token first;
    nx_start_request_token second;
    nx_start_request_result first_result;
    nx_start_request_result second_result;
    nx_start_request_status status;

    if (!nx_tmp_make(root, sizeof(root), "mgr-reuse")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:reuse", &prod), NX_OK);

    memset(&first, 0, sizeof(first));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &first, &first_result), NX_OK);
    NX_CHECK_INT(first_result.disposition, NX_START_CREATED);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &first, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_SUCCEEDED);

    memset(&second, 0, sizeof(second));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &second, &second_result), NX_OK);
    NX_CHECK_INT(second_result.disposition, NX_START_CREATED);
    /* Job slots are recycled, but ids and request sequences are monotonic; the
     * old token cannot receive the new job's terminal result. */
    NX_CHECK_INT(second_result.job_id > first_result.job_id, true);
    NX_CHECK_INT(second.request_seq > first.request_seq, true);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static void test_terminal_unacked_close_retires(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_result result;
    nx_start_request_status status;

    if (!nx_tmp_make(root, sizeof(root), "mgr-terminal-close")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:t", &prod), NX_OK);
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    drain_jobs(&mgr);
    /* Terminal but still unacked: close must not wait for an ACK. */
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &prod, 1), NX_OK);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_ACKED);
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &token), NX_OK);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_gap_full_keeps_terminal_until_prefix(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token tokens[10];
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "mgr-gap")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:gap", &prod), NX_OK);
    for (i = 0; i < 10; i++) {
        nx_start_request_result result;
        memset(&tokens[i], 0, sizeof(tokens[i]));
        NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                              &tokens[i], &result), NX_OK);
        NX_CHECK(result.disposition == NX_START_CREATED ||
                 result.disposition == NX_START_ATTACHED_TO_JOB);
    }
    drain_jobs(&mgr);
    /* Eight newest terminals fit the bounded gap set. The ninth out-of-order
     * terminal is refused rather than dropping its sequence. */
    for (i = 9; i >= 2; i--) {
        NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &tokens[i]), NX_OK);
    }
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &tokens[1]), NX_ERR_CONFLICT);
    /* The prefix ACK advances to the next sequence, then drains the stored
     * gaps; the previously refused token is no longer stuck. */
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &tokens[0]), NX_OK);
    for (i = 1; i < 10; i++) {
        NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &tokens[i]), NX_OK);
    }
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_final_shutdown_blocks_further_tokens(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_result result;
    nx_start_request_status status;

    if (!nx_tmp_make(root, sizeof(root), "mgr-final")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:final", &prod), NX_OK);
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);

    /* Final teardown retired the ledger and sealed registration. */
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &prod, 1), NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:final", &prod),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &token, &status, NULL),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_ERR_CONFLICT);
}

static void test_load_dir_rejects_live_timer_generation(void)
{
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_result result;

    if (!nx_tmp_make(root, sizeof(root), "mgr-loadguard")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:loadguard", &prod),
                 NX_OK);
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    /* The service is stopped, but a live producer generation and a retained
     * terminal token still make the manager lifetime non-reinitializable. */
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_ERR_CONFLICT);

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    /* Final shutdown released both bounded tables; a fresh load is legal. */
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_abandoned_gap_block_is_bounded_and_drains(void)
{
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token tokens[10];
    nx_start_request_status status;
    size_t i;

    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:abgap", &prod), NX_OK);
    for (i = 0; i < 10; i++) {
        nx_start_request_record *req = &mgr.start_requests[i];
        memset(req, 0, sizeof(*req));
        req->active = true;
        req->token.producer = prod;
        req->token.request_seq = (uint64_t)i + 1u;
        req->state = NX_TOKEN_ABANDONED_PENDING;
        req->disposition = NX_START_CREATED;
        /* Each synthetic occurrence has its own job so terminals can arrive
         * newest-first without a service process. */
        req->job_id = (uint64_t)(10u - i);
        tokens[i] = req->token;
    }
    /* Newest-first terminals fill the eight-entry gap set. Sequence 2 is the
     * ninth out-of-order terminal and must stay blocked, not be dropped. */
    for (i = 9; i >= 1; i--) {
        nx_mgr_tokens_job_terminal(&mgr, (uint64_t)(10u - i), NX_OK);
    }
    NX_CHECK_INT(mgr.start_requests[1].state, NX_TOKEN_ABANDONED_TERMINAL_BLOCKED);
    NX_CHECK(mgr.start_requests[1].active);
    /* Sequence 1 terminates and drains the blocked entry plus the gaps. */
    nx_mgr_tokens_job_terminal(&mgr, 10u, NX_OK);
    for (i = 0; i < 10; i++) {
        /* Retired entries stay queryable until the next allocation reclaims
         * the slot, but none may still be pending or blocked. */
        NX_CHECK(mgr.start_requests[i].state == NX_TOKEN_RETIRED ||
                 !mgr.start_requests[i].active);
    }
    NX_CHECK_INT(mgr.timer_producers[0].retired_through, 10);
    NX_CHECK_INT(nx_manager_start_request_query(&mgr, &tokens[1], &status, NULL), NX_OK);
    NX_CHECK_INT(status, NX_START_REQUEST_ACKED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void test_declined_requests_do_not_consume_sequence(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_token first;
    nx_start_request_token second;
    nx_start_request_result result;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "mgr-declinedseq")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:declined", &prod), NX_OK);
    for (i = 0; i < 3; i++) {
        memset(&token, 0, sizeof(token));
        NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "missing",
                                              NX_ACTIVATION_TIMER, &token, &result),
                     NX_OK);
        NX_CHECK_INT(result.disposition, NX_START_REJECTED);
        NX_CHECK_INT(token.request_seq, 0);
    }
    memset(&first, 0, sizeof(first));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &first, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    NX_CHECK_INT(first.request_seq, 1);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);

    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "missing", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(token.request_seq, 0);

    memset(&second, 0, sizeof(second));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &second, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_CREATED);
    NX_CHECK_INT(second.request_seq, 2);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);

    /* Out-of-order ACK exercises the gap set, then the prefix ACK must reach
     * exactly the last accepted sequence. Declined attempts leave no holes. */
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &second), NX_OK);
    NX_CHECK_INT(nx_manager_start_request_ack(&mgr, &first), NX_OK);
    NX_CHECK_INT(mgr.timer_producers[0].retired_through, 2);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void test_enqueue_failure_releases_request_reservation(void)
{
    char root[256];
    nx_manager mgr;
    nx_timer_producer_ref prod;
    nx_start_request_token token;
    nx_start_request_result result;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "mgr-enqueuefail")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    load_one(&mgr, root);
    NX_CHECK_INT(nx_manager_register_timer_producer(&mgr, "timer:enqfail", &prod), NX_OK);
    for (i = 0; i < NX_JOB_MAX; i++) {
        memset(&mgr.jobs[i], 0, sizeof(mgr.jobs[i]));
        mgr.jobs[i].active = true;
        mgr.jobs[i].kind = NX_JOB_STOP;
    }
    memset(&token, 0, sizeof(token));
    NX_CHECK_INT(nx_manager_start_request(&mgr, &prod, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_OK);
    NX_CHECK_INT(result.disposition, NX_START_RETRYABLE_CONFLICT);
    NX_CHECK_INT(token.request_seq, 0);
    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        NX_CHECK(!mgr.start_requests[i].active);
    }
    for (i = 0; i < NX_JOB_MAX; i++) {
        memset(&mgr.jobs[i], 0, sizeof(mgr.jobs[i]));
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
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
    test_register_and_start_lifecycle();
    test_attach_and_already_running();
    test_close_batch_atomic_and_idempotent();
    test_abandoned_token_retires_on_terminal();
    test_generation_isolates_old_tokens();
    test_job_slot_reuse();
    test_terminal_unacked_close_retires();
    test_gap_full_keeps_terminal_until_prefix();
    test_final_shutdown_blocks_further_tokens();
    test_abandoned_gap_block_is_bounded_and_drains();
    test_declined_requests_do_not_consume_sequence();
    test_enqueue_failure_releases_request_reservation();
    test_old_generation_terminal_updates_retired_summary();
    test_summary_counters_saturate();
    test_multi_generation_retired_summary_isolated();
    test_load_dir_rejects_live_timer_generation();
    if (nx_test_failures != 0) {
        fprintf(stderr, "%d/%d checks failed\n", nx_test_failures, nx_test_checks);
        return 1;
    }
    printf("%d checks passed\n", nx_test_checks);
    return 0;
}
