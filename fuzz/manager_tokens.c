#include "manager_internal.h"

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define NX_FUZZ_TOKEN_PRODUCERS 4
#define NX_FUZZ_TOKEN_KEYS 4

/* Exercises the bounded Manager producer/token state machine without starting
 * a process. Inputs drive registration, batch close, terminal delivery,
 * ACK/retire and shutdown. Synthetic request records are inserted through the
 * same internal records used by nx_manager_start_request(); the functions
 * under test still validate producer generations, watermarks and close
 * atomicity. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_manager mgr;
    nx_timer_producer_ref refs[NX_FUZZ_TOKEN_PRODUCERS];
    size_t ref_count = 0;
    uint64_t seq[NX_FUZZ_TOKEN_PRODUCERS] = {0};
    size_t i;
    static const char *const keys[NX_FUZZ_TOKEN_KEYS] = {
        "fuzz:a", "fuzz:b", "fuzz:c", "fuzz:d"
    };

    nx_manager_init(&mgr);
    for (i = 0; i < NX_FUZZ_TOKEN_KEYS && i < NX_FUZZ_TOKEN_PRODUCERS; i++) {
        if (nx_manager_register_timer_producer(&mgr, keys[i], &refs[ref_count]) == NX_OK) {
            ref_count++;
        }
    }

    for (i = 0; i < size; i++) {
        unsigned op = data[i] % 7u;
        unsigned arg = (unsigned)(i + 1u < size ? data[i + 1u] : 0u);
        size_t p = ref_count == 0 ? 0 : arg % ref_count;

        switch (op) {
        case 0:
            if (ref_count < NX_FUZZ_TOKEN_PRODUCERS) {
                char key[32];
                (void)memset(key, 0, sizeof(key));
                (void)snprintf(key, sizeof(key), "fuzz:extra-%u", arg);
                if (nx_manager_register_timer_producer(&mgr, key,
                                                       &refs[ref_count]) == NX_OK) {
                    ref_count++;
                }
            }
            break;
        case 1: {
            nx_timer_producer_ref batch[NX_FUZZ_TOKEN_PRODUCERS];
            size_t count = ref_count == 0 ? 0 : (size_t)(arg % 3u) + 1u;
            size_t k;
            for (k = 0; k < count && k < ref_count; k++) {
                batch[k] = refs[(p + k) % ref_count];
                if ((arg & (1u << k)) != 0) {
                    batch[k].producer_incarnation++;
                }
                if ((arg & (1u << (k + 4u))) != 0) {
                    batch[k].producer_id = arg;
                }
            }
            (void)nx_manager_timer_producers_close(&mgr, batch, count);
            break;
        }
        case 2:
        case 3: {
            nx_start_request_record *req;
            size_t slot;
            for (slot = 0; slot < NX_START_REQUEST_MAX; slot++) {
                if (!mgr.start_requests[slot].active) {
                    break;
                }
            }
            if (slot == NX_START_REQUEST_MAX) {
                break;
            }
            if (ref_count == 0) {
                break;
            }
            req = &mgr.start_requests[slot];
            memset(req, 0, sizeof(*req));
            req->active = true;
            req->token.producer = refs[p];
            seq[p]++;
            req->token.request_seq = seq[p];
            req->job_id = 1u + (arg % 3u);
            req->disposition = (op == 2) ? NX_START_CREATED
                                         : NX_START_ATTACHED_TO_JOB;
            req->state = (arg & 0x80u) != 0 ? NX_TOKEN_TERMINAL : NX_TOKEN_PENDING;
            break;
        }
        case 4:
            nx_mgr_tokens_job_terminal(&mgr, 1u + (arg % 3u),
                                       (arg & 0x40u) != 0 ? NX_OK : NX_ERR_IO);
            break;
        case 5: {
            nx_start_request_token token;
            nx_start_request_status status;
            nx_start_request_record *req;
            if (ref_count == 0) {
                break;
            }
            req = &mgr.start_requests[(arg % NX_START_REQUEST_MAX)];
            token = req->token;
            if ((arg & 0x20u) != 0) {
                token.request_seq++;
            }
            (void)nx_manager_start_request_query(&mgr, &token, &status, NULL);
            (void)nx_manager_start_request_ack(&mgr, &token);
            break;
        }
        case 6:
            (void)nx_manager_start_request(&mgr, &refs[p], "missing",
                                           NX_ACTIVATION_TIMER,
                                           &(nx_start_request_token){0},
                                           &(nx_start_request_result){0});
            break;
        default:
            break;
        }
    }
    (void)nx_manager_shutdown(&mgr);
    return 0;
}
