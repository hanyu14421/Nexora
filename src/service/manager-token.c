#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <string.h>

static void drain_abandoned_blocked(nx_manager *mgr, nx_timer_producer_record *prod);

static nx_timer_producer_record *find_producer(nx_manager *mgr, uint64_t id)
{
    size_t i;

    for (i = 0; i < NX_TIMER_PRODUCER_MAX; i++) {
        nx_timer_producer_record *prod = &mgr->timer_producers[i];
        if (prod->active && prod->producer_id == id) {
            return prod;
        }
    }
    return NULL;
}

static nx_timer_producer_record *find_producer_key(nx_manager *mgr, const char *key)
{
    size_t i;

    for (i = 0; i < NX_TIMER_PRODUCER_MAX; i++) {
        nx_timer_producer_record *prod = &mgr->timer_producers[i];
        if (prod->active && strcmp(prod->key, key) == 0) {
            return prod;
        }
    }
    return NULL;
}

static nx_timer_producer_record *free_producer(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < NX_TIMER_PRODUCER_MAX; i++) {
        if (!mgr->timer_producers[i].active) {
            return &mgr->timer_producers[i];
        }
    }
    return NULL;
}

static nx_start_request_record *find_request(nx_manager *mgr,
                                             const nx_start_request_token *token)
{
    size_t i;

    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        nx_start_request_record *req = &mgr->start_requests[i];
        if (!req->active) {
            continue;
        }
        if (req->token.producer.producer_id == token->producer.producer_id &&
            req->token.producer.producer_incarnation ==
                token->producer.producer_incarnation &&
            req->token.request_seq == token->request_seq) {
            return req;
        }
    }
    return NULL;
}

static nx_start_request_record *free_request(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        if (!mgr->start_requests[i].active) {
            return &mgr->start_requests[i];
        }
    }
    /* Retired requests no longer participate in job delivery. Reclaim their
     * slot only after retirement; terminal-unacked and abandoned requests
     * stay allocated until close/ACK resolves them. */
    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        if (mgr->start_requests[i].state == NX_TOKEN_RETIRED) {
            mgr->start_requests[i].active = false;
            return &mgr->start_requests[i];
        }
    }
    return NULL;
}

static bool producer_ref_matches(const nx_manager *mgr, const nx_timer_producer_ref *ref)
{
    nx_timer_producer_record *prod;

    if (mgr == NULL || ref == NULL || ref->manager_incarnation != mgr->incarnation) {
        return false;
    }
    prod = find_producer((nx_manager *)mgr, ref->producer_id);
    if (prod == NULL || prod->generation != ref->producer_incarnation) {
        return false;
    }
    return !prod->closed;
}

/* Retire `seq` only when its prefix is complete. Out-of-order ACKs wait in a
 * bounded gap set. A full gap set leaves the token terminal rather than
 * dropping it or moving the watermark past an unknown sequence. */
static bool retire_sequence(nx_timer_producer_record *prod, uint64_t seq)
{
    size_t i;

    if (seq == 0 || seq <= prod->retired_through) {
        return true;
    }
    /* Never wrap the watermark. The final sequence needs an explicit
     * generation restart, not an overflowing increment. */
    if (seq == UINT64_MAX) {
        return false;
    }
    if (seq == prod->retired_through + 1) {
        prod->retired_through = seq;
        for (;;) {
            bool advanced = false;
            for (i = 0; i < prod->retired_gap_count; i++) {
                if (prod->retired_gaps[i] == prod->retired_through + 1) {
                    prod->retired_gaps[i] =
                        prod->retired_gaps[prod->retired_gap_count - 1];
                    prod->retired_gap_count--;
                    prod->retired_through++;
                    advanced = true;
                    break;
                }
            }
            if (!advanced) {
                break;
            }
        }
        return true;
    }
    for (i = 0; i < prod->retired_gap_count; i++) {
        if (prod->retired_gaps[i] == seq) {
            return true;
        }
    }
    if (prod->retired_gap_count >= NX_TIMER_RETIRED_GAP_MAX) {
        return false;
    }
    prod->retired_gaps[prod->retired_gap_count++] = seq;
    return true;
}

static void fill_result(nx_start_request_result *out, const nx_start_request_token *token,
                        uint64_t job_id, nx_start_disposition disposition, nx_error error)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->token = *token;
    out->job_id = job_id;
    out->disposition = disposition;
    out->error = error;
}

static void summary_inc(uint64_t *value)
{
    if (*value != UINT64_MAX) {
        (*value)++;
    }
}

static uint64_t summary_sat_add(uint64_t a, uint64_t b)
{
    if (a > UINT64_MAX - b) {
        return UINT64_MAX;
    }
    return a + b;
}

static void summary_merge(nx_timer_producer_summary *dst,
                          const nx_timer_producer_summary *src)
{
    dst->created = summary_sat_add(dst->created, src->created);
    dst->attached = summary_sat_add(dst->attached, src->attached);
    dst->succeeded = summary_sat_add(dst->succeeded, src->succeeded);
    dst->failed = summary_sat_add(dst->failed, src->failed);
    dst->abandoned = summary_sat_add(dst->abandoned, src->abandoned);
    dst->retired = summary_sat_add(dst->retired, src->retired);
    dst->declined = summary_sat_add(dst->declined, src->declined);
}

static nx_start_request_record *record_request(nx_manager *mgr,
                                               const nx_start_request_token *token)
{
    nx_start_request_record *req = free_request(mgr);

    if (req == NULL) {
        return NULL;
    }
    memset(req, 0, sizeof(*req));
    req->active = true;
    req->token = *token;
    req->state = NX_TOKEN_PENDING;
    return req;
}

static uint64_t find_covering_start_job(const nx_manager *mgr, size_t service_index,
                                        bool *found)
{
    size_t i;
    size_t j;

    *found = false;
    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];
        if (!job->active || job->done || job->kind != NX_JOB_START) {
            continue;
        }
        for (j = 0; j < job->plan.count; j++) {
            if (job->plan.entries[j].index == service_index) {
                *found = true;
                return job->id;
            }
        }
    }
    return 0;
}

static bool plan_has_external_conflict(const nx_manager *mgr, const nx_start_plan *plan)
{
    size_t i;

    for (i = 0; i < plan->count; i++) {
        size_t idx = plan->entries[i].index;
        const nx_service *svc;
        size_t k;

        if (idx >= mgr->count) {
            continue;
        }
        svc = &mgr->services[idx];
        for (k = 0; k < mgr->count; k++) {
            const nx_service *other = &mgr->services[k];
            if (other == svc || !nx_mgr_unit_conflicts(&svc->unit, &other->unit)) {
                continue;
            }
            if (nx_lifecycle_state(&other->life) == NX_SERVICE_STOPPED &&
                !other->has_proc && !other->exec_stop_active &&
                !other->restart_pending) {
                continue;
            }
            return true;
        }
    }
    return false;
}

nx_error nx_manager_register_timer_producer(nx_manager *mgr, const char *producer_key,
                                            nx_timer_producer_ref *out)
{
    nx_timer_producer_record *prod;
    size_t key_len;

    if (mgr == NULL || producer_key == NULL || out == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->timer_shutdown_active || mgr->timer_shutdown_final) {
        return NX_ERR_CONFLICT;
    }
    key_len = strlen(producer_key);
    if (key_len == 0 || key_len >= NX_UNIT_NAME_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    prod = find_producer_key(mgr, producer_key);
    if (prod != NULL && !prod->closed) {
        out->manager_incarnation = mgr->incarnation;
        out->producer_id = prod->producer_id;
        out->producer_incarnation = prod->generation;
        return NX_OK;
    }
    if (prod == NULL) {
        prod = free_producer(mgr);
        if (prod == NULL) {
            return NX_ERR_CONFLICT;
        }
        memset(prod, 0, sizeof(*prod));
        prod->active = true;
        prod->producer_id = ++mgr->timer_producer_seq;
        (void)snprintf(prod->key, sizeof(prod->key), "%s", producer_key);
    }
    /* A closed generation restarts with the same stable producer id but a new
     * incarnation. Its request sequence and watermark start over; old tokens
     * carry the old incarnation and can never match this generation. */
    prod->closed = false;
    prod->generation = ++mgr->timer_producer_generation_seq;
    prod->next_request_seq = 0;
    prod->retired_through = 0;
    prod->retired_gap_count = 0;
    summary_merge(&prod->retired_summary, &prod->summary);
    memset(&prod->summary, 0, sizeof(prod->summary));
    out->manager_incarnation = mgr->incarnation;
    out->producer_id = prod->producer_id;
    out->producer_incarnation = prod->generation;
    return NX_OK;
}

static bool request_capacity_available(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        if (!mgr->start_requests[i].active ||
            mgr->start_requests[i].state == NX_TOKEN_RETIRED) {
            return true;
        }
    }
    return false;
}

static void decline_request(nx_manager *mgr, nx_timer_producer_record *prod,
                            nx_start_request_result *out,
                            const nx_start_request_token *token,
                            nx_start_disposition disposition, nx_error error)
{
    (void)mgr;
    summary_inc(&prod->summary.declined);
    fill_result(out, token, 0, disposition, error);
}

static bool prepare_token_sequence(nx_timer_producer_record *prod,
                                   const nx_timer_producer_ref *producer,
                                   nx_start_request_token *token)
{
    if (token->request_seq != 0) {
        token->producer = *producer;
        return true;
    }
    if (prod->next_request_seq == UINT64_MAX) {
        return false;
    }
    token->producer = *producer;
    token->request_seq = prod->next_request_seq + 1;
    return true;
}

static void commit_token_sequence(nx_timer_producer_record *prod,
                                  const nx_start_request_token *token)
{
    if (token->request_seq > prod->next_request_seq) {
        prod->next_request_seq = token->request_seq;
    }
}

nx_error nx_manager_start_request(nx_manager *mgr, const nx_timer_producer_ref *producer,
                                  const char *name, nx_activation_reason source,
                                  nx_start_request_token *token,
                                  nx_start_request_result *out)
{
    nx_start_request_record *req;
    nx_timer_producer_record *prod;
    nx_start_plan plan;
    nx_unit_diag diag;
    nx_service *requested;
    nx_service_state state;
    size_t idx;
    uint64_t before_job_seq;
    uint64_t job_id;
    uint64_t base_seq;
    bool has_job;
    nx_error err;

    if (mgr == NULL || producer == NULL || name == NULL || token == NULL || out == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->timer_shutdown_active || mgr->timer_shutdown_final) {
        return NX_ERR_CONFLICT;
    }
    if (producer->manager_incarnation != mgr->incarnation) {
        return NX_ERR_NOT_FOUND;
    }
    if (!producer_ref_matches(mgr, producer)) {
        return NX_ERR_NOT_FOUND;
    }
    prod = find_producer(mgr, producer->producer_id);
    if (prod == NULL) {
        return NX_ERR_NOT_FOUND;
    }
    base_seq = token->request_seq;
    if (base_seq != 0) {
        if (token->producer.manager_incarnation != mgr->incarnation ||
            token->producer.producer_id != producer->producer_id ||
            token->producer.producer_incarnation != producer->producer_incarnation) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        req = find_request(mgr, token);
        if (req != NULL) {
            /* Retrying an accepted token returns the original job/result and
             * never creates a second job. */
            fill_result(out, &req->token, req->job_id, req->disposition,
                        req->state == NX_TOKEN_TERMINAL ? req->result : NX_OK);
            return NX_OK;
        }
        /* A legacy non-accepted occurrence may retain its token for a later
         * retry, but it must stay inside this generation's unreclaimed range. */
        if (token->request_seq <= prod->retired_through ||
            token->request_seq > prod->next_request_seq) {
            return NX_ERR_NOT_FOUND;
        }
    }

    requested = nx_mgr_find_service(mgr, name);
    if (requested == NULL) {
        decline_request(mgr, prod, out, token, NX_START_REJECTED, NX_ERR_NOT_FOUND);
        return NX_OK;
    }
    idx = (size_t)(requested - mgr->services);
    if (idx >= mgr->count) {
        return NX_ERR_INTERNAL;
    }
    if (prod->retired_gap_count >= NX_TIMER_RETIRED_GAP_MAX ||
        !request_capacity_available(mgr)) {
        /* Bounded backpressure: never accept work the ledger cannot retain. */
        decline_request(mgr, prod, out, token, NX_START_QUEUED_NOT_ACCEPTED,
                        NX_ERR_CONFLICT);
        return NX_OK;
    }

    state = nx_lifecycle_state(&requested->life);
    if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING) {
        job_id = find_covering_start_job(mgr, idx, &has_job);
        if (has_job) {
            if (!prepare_token_sequence(prod, producer, token)) {
                decline_request(mgr, prod, out, token, NX_START_REJECTED,
                                NX_ERR_OVERFLOW);
                return NX_OK;
            }
            req = record_request(mgr, token);
            if (req == NULL) {
                token->request_seq = base_seq;
                decline_request(mgr, prod, out, token, NX_START_QUEUED_NOT_ACCEPTED,
                                NX_ERR_CONFLICT);
                return NX_OK;
            }
            commit_token_sequence(prod, token);
            req->disposition = NX_START_ATTACHED_TO_JOB;
            req->job_id = job_id;
            *token = req->token;
            requested->activation_sources |= (unsigned)source;
            summary_inc(&prod->summary.attached);
            fill_result(out, &req->token, job_id, NX_START_ATTACHED_TO_JOB, NX_OK);
            return NX_OK;
        }
        decline_request(mgr, prod, out, token, NX_START_ALREADY_RUNNING_OTHER, NX_OK);
        return NX_OK;
    }
    if (state == NX_SERVICE_STOPPING || requested->stop_queued ||
        requested->conflict_start_pending) {
        decline_request(mgr, prod, out, token, NX_START_QUEUED_NOT_ACCEPTED, NX_OK);
        return NX_OK;
    }
    if (requested->has_proc) {
        decline_request(mgr, prod, out, token, NX_START_RETRYABLE_CONFLICT,
                        NX_ERR_CONFLICT);
        return NX_OK;
    }
    err = nx_service_graph_plan(&mgr->graph, name, &plan, &diag);
    if (err != NX_OK) {
        decline_request(mgr, prod, out, token, NX_START_REJECTED, err);
        return NX_OK;
    }
    if (plan_has_external_conflict(mgr, &plan)) {
        decline_request(mgr, prod, out, token, NX_START_RETRYABLE_CONFLICT,
                        NX_ERR_CONFLICT);
        return NX_OK;
    }
    job_id = find_covering_start_job(mgr, idx, &has_job);
    if (has_job) {
        if (!prepare_token_sequence(prod, producer, token)) {
            decline_request(mgr, prod, out, token, NX_START_REJECTED,
                            NX_ERR_OVERFLOW);
            return NX_OK;
        }
        req = record_request(mgr, token);
        if (req == NULL) {
            token->request_seq = base_seq;
            decline_request(mgr, prod, out, token, NX_START_QUEUED_NOT_ACCEPTED,
                            NX_ERR_CONFLICT);
            return NX_OK;
        }
        commit_token_sequence(prod, token);
        req->disposition = NX_START_ATTACHED_TO_JOB;
        req->job_id = job_id;
        *token = req->token;
        requested->activation_sources |= (unsigned)source;
        summary_inc(&prod->summary.attached);
        fill_result(out, &req->token, job_id, NX_START_ATTACHED_TO_JOB, NX_OK);
        return NX_OK;
    }

    /* Reserve the ledger slot before any visible Job side effect. A failed
     * enqueue releases the reservation, so no Job can exist without a token. */
    if (!prepare_token_sequence(prod, producer, token)) {
        decline_request(mgr, prod, out, token, NX_START_REJECTED, NX_ERR_OVERFLOW);
        return NX_OK;
    }
    req = record_request(mgr, token);
    if (req == NULL) {
        token->request_seq = base_seq;
        decline_request(mgr, prod, out, token, NX_START_QUEUED_NOT_ACCEPTED,
                        NX_ERR_CONFLICT);
        return NX_OK;
    }
    before_job_seq = mgr->job_seq;
    err = nx_mgr_enqueue_start_plan(mgr, &plan, name, true);
    if (err != NX_OK || mgr->job_seq == before_job_seq) {
        req->active = false;
        memset(req, 0, sizeof(*req));
        token->request_seq = base_seq;
        decline_request(mgr, prod, out, token,
                        err != NX_OK ? NX_START_RETRYABLE_CONFLICT : NX_START_REJECTED,
                        err != NX_OK ? err : NX_ERR_CONFLICT);
        return NX_OK;
    }
    job_id = mgr->job_seq;
    commit_token_sequence(prod, token);
    req->job_id = job_id;
    req->disposition = NX_START_CREATED;
    *token = req->token;
    requested->activation_sources |= (unsigned)source;
    summary_inc(&prod->summary.created);
    fill_result(out, &req->token, job_id, NX_START_CREATED, NX_OK);
    return NX_OK;
}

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
    prod = find_producer(mgr, token->producer.producer_id);
    if (prod == NULL || prod->generation != token->producer.producer_incarnation) {
        *status = NX_START_REQUEST_STALE;
        return NX_OK;
    }
    req = find_request(mgr, token);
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
    prod = find_producer(mgr, token->producer.producer_id);
    if (prod == NULL || prod->generation != token->producer.producer_incarnation) {
        return NX_ERR_NOT_FOUND;
    }
    req = find_request(mgr, token);
    if (req == NULL) {
        return NX_ERR_NOT_FOUND;
    }
    if (req->state == NX_TOKEN_PENDING || req->state == NX_TOKEN_ABANDONED_PENDING) {
        return NX_ERR_CONFLICT;
    }
    if (req->state == NX_TOKEN_ACKED || req->state == NX_TOKEN_RETIRED) {
        return NX_OK;
    }
    if (!retire_sequence(prod, token->request_seq)) {
        /* Gap set full: keep the terminal token, do not advance the watermark. */
        return NX_ERR_CONFLICT;
    }
    req->state = NX_TOKEN_RETIRED;
    summary_inc(&prod->summary.retired);
    drain_abandoned_blocked(mgr, prod);
    return NX_OK;
}

static void drain_abandoned_blocked(nx_manager *mgr, nx_timer_producer_record *prod)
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
            if (retire_sequence(prod, req->token.request_seq)) {
                req->state = NX_TOKEN_RETIRED;
                summary_inc(&prod->summary.retired);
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
        prod = find_producer(mgr, req->token.producer.producer_id);
        req->result = result;
        if (req->state == NX_TOKEN_ABANDONED_PENDING) {
            bool same_manager =
                req->token.producer.manager_incarnation == mgr->incarnation;
            bool same_generation = same_manager && prod != NULL &&
                prod->generation == req->token.producer.producer_incarnation;
            req->state = NX_TOKEN_TERMINAL;
            req->abandoned = true;
            if (same_generation) {
                summary_inc(&prod->summary.abandoned);
                if (retire_sequence(prod, req->token.request_seq)) {
                    req->state = NX_TOKEN_RETIRED;
                    summary_inc(&prod->summary.retired);
                } else {
                    /* Gap set is full. The abandoned occurrence stays in a
                     * dedicated blocked state, never dropped and never used
                     * to move the watermark past an unknown sequence. */
                    req->state = NX_TOKEN_ABANDONED_TERMINAL_BLOCKED;
                }
                /* A prefix terminal in this batch may have opened room for a
                 * previously blocked abandoned entry. */
                drain_abandoned_blocked(mgr, prod);
            } else if (same_manager && prod != NULL) {
                /* Old generation in this same Manager incarnation: never move
                 * the new generation's watermark, but account the old Job
                 * result in the bounded retired-generation summary. */
                if (result == NX_OK) {
                    summary_inc(&prod->retired_summary.succeeded);
                } else {
                    summary_inc(&prod->retired_summary.failed);
                }
                summary_inc(&prod->retired_summary.retired);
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
                summary_inc(&prod->summary.succeeded);
            } else {
                summary_inc(&prod->summary.failed);
            }
            drain_abandoned_blocked(mgr, prod);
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
        prod = find_producer(mgr, refs[i].producer_id);
        if (prod == NULL) {
            return NX_ERR_NOT_FOUND;
        }
        if (prod->generation != refs[i].producer_incarnation) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        for (j = 0; j < plan->count; j++) {
            if (plan->selected[j]->producer_id != prod->producer_id) {
                continue;
            }
            if (plan->selected[j]->generation != prod->generation) {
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
                summary_inc(&prod->summary.abandoned);
            } else if (req->state == NX_TOKEN_TERMINAL) {
                /* Terminal but not yet ACKed: close may retire it directly.
                 * If the bounded gap set is full, keep the token terminal. */
                if (retire_sequence(prod, req->token.request_seq)) {
                    req->state = NX_TOKEN_RETIRED;
                    summary_inc(&prod->summary.retired);
                }
            }
        }
        drain_abandoned_blocked(mgr, prod);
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
        prod = find_producer(mgr, req->token.producer.producer_id);
        if (prod != NULL && prod->generation ==
                                req->token.producer.producer_incarnation &&
            req->state != NX_TOKEN_RETIRED) {
            summary_inc(&prod->summary.retired);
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
