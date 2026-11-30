#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <string.h>

nx_error nx_manager_start_request_query(nx_manager *mgr,
                                        const nx_start_request_token *token,
                                        nx_start_request_status *status,
                                        nx_error *result)
{
    nx_start_request_record *req;
    nx_timer_producer_record *prod;

    if (mgr == NULL || token == NULL || status == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->timer_shutdown_final) {
        return NX_ERR_CONFLICT;
    }
    if (token->producer.manager_incarnation != mgr->incarnation) {
        *status = NX_START_REQUEST_STALE;
        return NX_OK;
    }
    prod = nx_mgr_token_find_producer(mgr, token->producer.producer_id);
    if (prod == NULL || prod->generation != token->producer.producer_incarnation) {
        *status = NX_START_REQUEST_STALE;
        return NX_OK;
    }
    req = nx_mgr_token_find_request(mgr, token);
    if (req == NULL) {
        *status = NX_START_REQUEST_UNKNOWN;
        return NX_OK;
    }
    if (result != NULL) {
        *result = req->result;
    }
    switch (req->state) {
    case NX_TOKEN_PENDING:
        *status = NX_START_REQUEST_PENDING;
        break;
    case NX_TOKEN_TERMINAL:
        *status = req->result == NX_OK ? NX_START_REQUEST_SUCCEEDED
                                       : NX_START_REQUEST_FAILED;
        break;
    case NX_TOKEN_ACKED:
    case NX_TOKEN_RETIRED:
        *status = NX_START_REQUEST_ACKED;
        break;
    case NX_TOKEN_ABANDONED_PENDING:
    case NX_TOKEN_ABANDONED_TERMINAL_BLOCKED:
        *status = NX_START_REQUEST_ABANDONED;
        break;
    default:
        *status = NX_START_REQUEST_UNKNOWN;
        break;
    }
    return NX_OK;
}

nx_error nx_manager_start_request_ack(nx_manager *mgr,
                                      const nx_start_request_token *token)
{
    nx_start_request_record *req;
    nx_timer_producer_record *prod;

    if (mgr == NULL || token == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (token->producer.manager_incarnation != mgr->incarnation) {
        return NX_ERR_NOT_FOUND;
    }
    prod = nx_mgr_token_find_producer(mgr, token->producer.producer_id);
    if (prod == NULL || prod->generation != token->producer.producer_incarnation) {
        return NX_ERR_NOT_FOUND;
    }
    req = nx_mgr_token_find_request(mgr, token);
    if (req == NULL) {
        return NX_ERR_NOT_FOUND;
    }
    if (req->state == NX_TOKEN_PENDING || req->state == NX_TOKEN_ABANDONED_PENDING) {
        return NX_ERR_CONFLICT;
    }
    if (req->state == NX_TOKEN_ACKED || req->state == NX_TOKEN_RETIRED) {
        return NX_OK;
    }
    if (!nx_mgr_token_retire_sequence(prod, token->request_seq)) {
        /* Gap set full: keep the terminal token, do not advance the watermark. */
        return NX_ERR_CONFLICT;
    }
    req->state = NX_TOKEN_RETIRED;
    nx_mgr_token_summary_inc(&prod->summary.retired);
    nx_mgr_token_drain_abandoned_blocked(mgr, prod);
    return NX_OK;
}

void nx_mgr_token_drain_abandoned_blocked(nx_manager *mgr, nx_timer_producer_record *prod)
{
    bool progress = true;

    while (progress) {
        size_t i;
        progress = false;
        for (i = 0; i < NX_START_REQUEST_MAX; i++) {
            nx_start_request_record *req = &mgr->start_requests[i];
            if (!req->active ||
                req->state != NX_TOKEN_ABANDONED_TERMINAL_BLOCKED ||
                req->token.producer.producer_id != prod->producer_id ||
                req->token.producer.producer_incarnation != prod->generation) {
                continue;
            }
            if (nx_mgr_token_retire_sequence(prod, req->token.request_seq)) {
                req->state = NX_TOKEN_RETIRED;
                nx_mgr_token_summary_inc(&prod->summary.retired);
                progress = true;
            }
        }
    }
}

void nx_mgr_tokens_job_terminal(nx_manager *mgr, uint64_t job_id, nx_error result)
{
    size_t i;

    if (mgr == NULL || job_id == 0) {
        return;
    }
    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        nx_start_request_record *req = &mgr->start_requests[i];
        nx_timer_producer_record *prod;

        if (!req->active || req->job_id != job_id) {
            continue;
        }
        if (req->state != NX_TOKEN_PENDING && req->state != NX_TOKEN_ABANDONED_PENDING) {
            continue;
        }
        prod = nx_mgr_token_find_producer(mgr, req->token.producer.producer_id);
        req->result = result;
        if (req->state == NX_TOKEN_ABANDONED_PENDING) {
            bool same_manager =
                req->token.producer.manager_incarnation == mgr->incarnation;
            bool same_generation = same_manager && prod != NULL &&
                prod->generation == req->token.producer.producer_incarnation;
            req->state = NX_TOKEN_TERMINAL;
            req->abandoned = true;
            if (same_generation) {
                nx_mgr_token_summary_inc(&prod->summary.abandoned);
                if (nx_mgr_token_retire_sequence(prod, req->token.request_seq)) {
                    req->state = NX_TOKEN_RETIRED;
                    nx_mgr_token_summary_inc(&prod->summary.retired);
                } else {
                    /* Gap set is full. The abandoned occurrence stays in a
                     * dedicated blocked state, never dropped and never used
                     * to move the watermark past an unknown sequence. */
                    req->state = NX_TOKEN_ABANDONED_TERMINAL_BLOCKED;
                }
                /* A prefix terminal in this batch may have opened room for a
                 * previously blocked abandoned entry. */
                nx_mgr_token_drain_abandoned_blocked(mgr, prod);
            } else if (same_manager && prod != NULL) {
                /* Old generation in this same Manager incarnation: never move
                 * the new generation's watermark, but account the old Job
                 * result in the bounded retired-generation summary. */
                if (result == NX_OK) {
                    nx_mgr_token_summary_inc(&prod->retired_summary.succeeded);
                } else {
                    nx_mgr_token_summary_inc(&prod->retired_summary.failed);
                }
                nx_mgr_token_summary_inc(&prod->retired_summary.retired);
                req->state = NX_TOKEN_RETIRED;
            } else {
                req->state = NX_TOKEN_RETIRED;
            }
            continue;
        }
        req->state = NX_TOKEN_TERMINAL;
        if (prod != NULL &&
            req->token.producer.manager_incarnation == mgr->incarnation &&
            prod->generation == req->token.producer.producer_incarnation) {
            if (result == NX_OK) {
                nx_mgr_token_summary_inc(&prod->summary.succeeded);
            } else {
                nx_mgr_token_summary_inc(&prod->summary.failed);
            }
            nx_mgr_token_drain_abandoned_blocked(mgr, prod);
        }
    }
}

typedef struct {
    nx_timer_producer_record *selected[NX_TIMER_PRODUCER_MAX];
    size_t count;
} nx_timer_close_plan;

static nx_error timer_close_prepare(nx_manager *mgr, const nx_timer_producer_ref *refs,
                                   size_t count, nx_timer_close_plan *plan)
{
    size_t i;
    size_t j;

    memset(plan, 0, sizeof(*plan));
    if (count == 0) {
        return NX_OK;
    }
    if (refs == NULL || count > NX_TIMER_PRODUCER_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < count; i++) {
        nx_timer_producer_record *prod;
        bool duplicate = false;

        if (refs[i].manager_incarnation != mgr->incarnation) {
            return NX_ERR_NOT_FOUND;
        }
        prod = nx_mgr_token_find_producer(mgr, refs[i].producer_id);
        if (prod == NULL) {
            return NX_ERR_NOT_FOUND;
        }
        if (prod->generation != refs[i].producer_incarnation) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        for (j = 0; j < plan->count; j++) {
            nx_timer_producer_record *other = plan->selected[j];

            /* count only advances after a non-NULL selection, but keep the
             * invariant explicit so corrupt state cannot become a NULL deref. */
            if (other == NULL) {
                return NX_ERR_INTERNAL;
            }
            if (other->producer_id != prod->producer_id) {
                continue;
            }
            if (other->generation != prod->generation) {
                return NX_ERR_INVALID_ARGUMENT;
            }
            duplicate = true;
            break;
        }
        if (!duplicate) {
            plan->selected[plan->count++] = prod;
        }
    }
    return NX_OK;
}

static void timer_close_commit(nx_manager *mgr, const nx_timer_close_plan *plan)
{
    size_t i;

    for (i = 0; i < plan->count; i++) {
        nx_timer_producer_record *prod = plan->selected[i];
        size_t k;

        prod->closed = true;
        for (k = 0; k < NX_START_REQUEST_MAX; k++) {
            nx_start_request_record *req = &mgr->start_requests[k];
            if (!req->active ||
                req->token.producer.producer_id != prod->producer_id ||
                req->token.producer.producer_incarnation != prod->generation) {
                continue;
            }
            if (req->state == NX_TOKEN_PENDING) {
                req->state = NX_TOKEN_ABANDONED_PENDING;
                req->abandoned = true;
                nx_mgr_token_summary_inc(&prod->summary.abandoned);
            } else if (req->state == NX_TOKEN_TERMINAL) {
                /* Terminal but not yet ACKed: close may retire it directly.
                 * If the bounded gap set is full, keep the token terminal. */
                if (nx_mgr_token_retire_sequence(prod, req->token.request_seq)) {
                    req->state = NX_TOKEN_RETIRED;
                    nx_mgr_token_summary_inc(&prod->summary.retired);
                }
            }
        }
        nx_mgr_token_drain_abandoned_blocked(mgr, prod);
    }
}

nx_error nx_manager_timer_producers_close(nx_manager *mgr,
                                          const nx_timer_producer_ref *refs,
                                          size_t count)
{
    nx_timer_close_plan plan;
    nx_error err;

    if (mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->timer_shutdown_active || mgr->timer_shutdown_final) {
        return NX_ERR_CONFLICT;
    }
    err = timer_close_prepare(mgr, refs, count, &plan);
    if (err != NX_OK) {
        return err;
    }
    timer_close_commit(mgr, &plan);
    return NX_OK;
}

void nx_mgr_close_all_timer_producers_for_shutdown(nx_manager *mgr)
{
    nx_timer_producer_ref refs[NX_TIMER_PRODUCER_MAX];
    nx_timer_close_plan plan;
    size_t count = 0;
    size_t i;

    if (mgr == NULL || mgr->timer_shutdown_final) {
        return;
    }
    for (i = 0; i < NX_TIMER_PRODUCER_MAX; i++) {
        if (mgr->timer_producers[i].active) {
            refs[count].manager_incarnation = mgr->incarnation;
            refs[count].producer_id = mgr->timer_producers[i].producer_id;
            refs[count].producer_incarnation = mgr->timer_producers[i].generation;
            count++;
        }
    }
    if (timer_close_prepare(mgr, refs, count, &plan) == NX_OK) {
        timer_close_commit(mgr, &plan);
    }
    /* Final teardown cannot wait for a future Job terminal event. Retire all
     * remaining tokens and leave only their bounded summaries. */
    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        nx_start_request_record *req = &mgr->start_requests[i];
        nx_timer_producer_record *prod;
        if (!req->active) {
            continue;
        }
        prod = nx_mgr_token_find_producer(mgr, req->token.producer.producer_id);
        if (prod != NULL && prod->generation ==
                                req->token.producer.producer_incarnation &&
            req->state != NX_TOKEN_RETIRED) {
            nx_mgr_token_summary_inc(&prod->summary.retired);
        }
        req->state = NX_TOKEN_RETIRED;
        req->active = false;
    }
    /* The manager lifetime is over. Release both bounded tables so a later
     * explicit load_dir() can start from a clean incarnation; rejected calls
     * still fail through timer_shutdown_final. */
    for (i = 0; i < NX_TIMER_PRODUCER_MAX; i++) {
        mgr->timer_producers[i].active = false;
    }
    mgr->timer_shutdown_final = true;
}
