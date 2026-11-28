/* PID 1 identity.
 *
 * This module answers one narrow question: is the current process the PID 1
 * of the initial PID namespace, or the PID 1 of an isolated namespace, or an
 * ordinary process? It deliberately does not adopt, signal or reap. */
#ifndef NEXORA_PID1_ENVIRONMENT_H
#define NEXORA_PID1_ENVIRONMENT_H

#include <stdbool.h>

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"
#include "nexora/environment/detect.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_PID_SCOPE_UNKNOWN = 0,
    NX_PID_SCOPE_NOT_PID1,      /* ordinary process */
    NX_PID_SCOPE_NAMESPACE_INIT,/* pid 1 inside an isolated PID namespace */
    NX_PID_SCOPE_HOST_INIT      /* pid 1 of the initial PID namespace */
} nx_pid_scope;

typedef struct {
    nx_status status;
    bool is_pid1;
    int pid;
    nx_pid_scope scope;
    bool pid_namespace_isolated;
    nx_status namespace_status;
    bool host_pid1_observable; /* false inside any isolated PID namespace */
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_pid1_identity;

const char *nx_pid_scope_name(nx_pid_scope scope);

void nx_pid1_identity_init(nx_pid1_identity *identity);

/* Pure scope decision, separated from process/file probing so it can be
 * tested without getpid()==1. `ns_status`/`ns_is_init` come from
 * nx_namespace_pid_init(); `nspid_depth` is 0 when unknown.
 *
 * Rules: reliable namespace inode wins; NSpid depth is corroboration only.
 * A non-initial namespace is NAMESPACE_INIT even at NSpid depth 1. Only when
 * the inode is unreadable may NSpid > 1 support NAMESPACE_INIT; otherwise the
 * answer is UNKNOWN. An inode/NSpid conflict is recorded and downgraded. */
void nx_pid1_scope_classify(nx_pid1_identity *identity, nx_status ns_status, bool ns_is_init,
                            int nspid_depth);

/* env may be NULL; when supplied it is only used for already-established
 * container context, never to override namespace evidence. */
nx_error nx_pid1_identity_detect(const char *root, const nx_environment *env,
                                nx_pid1_identity *identity);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_ENVIRONMENT_H */
