#include "nexora/pid1/environment.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nexora/common/io.h"
#include "nexora/environment/namespace.h"

const char *nx_pid_scope_name(nx_pid_scope scope)
{
    switch (scope) {
    case NX_PID_SCOPE_NOT_PID1:
        return "not-pid1";
    case NX_PID_SCOPE_NAMESPACE_INIT:
        return "namespace-init";
    case NX_PID_SCOPE_HOST_INIT:
        return "host-init";
    case NX_PID_SCOPE_UNKNOWN:
    default:
        return "unknown";
    }
}

void nx_pid1_identity_init(nx_pid1_identity *identity)
{
    if (identity == NULL) {
        return;
    }
    memset(identity, 0, sizeof(*identity));
    identity->status = NX_STATUS_UNKNOWN;
    identity->scope = NX_PID_SCOPE_UNKNOWN;
    identity->namespace_status = NX_STATUS_UNKNOWN;
    identity->confidence = NX_CONFIDENCE_NONE;
    nx_evidence_init(&identity->evidence);
}

void nx_pid1_scope_classify(nx_pid1_identity *identity, nx_status ns_status, bool ns_is_init,
                            int nspid_depth)
{
    if (identity == NULL) {
        return;
    }

    if (!identity->is_pid1) {
        identity->scope = NX_PID_SCOPE_NOT_PID1;
        identity->status = NX_STATUS_DETECTED;
        identity->confidence = NX_CONFIDENCE_HIGH;
        return;
    }

    if (ns_status == NX_STATUS_DETECTED) {
        if (ns_is_init) {
            if (nspid_depth > 1) {
                identity->scope = NX_PID_SCOPE_UNKNOWN;
                identity->status = NX_STATUS_UNKNOWN;
                identity->confidence = NX_CONFIDENCE_NONE;
                (void)nx_evidence_add(&identity->evidence, "pid1/identity", NX_STATUS_UNKNOWN,
                                      NX_CONFIDENCE_NONE,
                                      "initial pid namespace inode conflicts with nspid_depth=%d",
                                      nspid_depth);
                return;
            }
            identity->scope = NX_PID_SCOPE_HOST_INIT;
            identity->status = NX_STATUS_DETECTED;
            identity->confidence = NX_CONFIDENCE_HIGH;
            (void)nx_evidence_add(&identity->evidence, "pid1/identity", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_HIGH,
                                  "pid 1 of the initial PID namespace (inode match)");
            return;
        }
        /* The inode is authoritative: an isolated namespace stays isolated
         * even when NSpid only shows a single level (container PID 1). */
        identity->scope = NX_PID_SCOPE_NAMESPACE_INIT;
        identity->status = NX_STATUS_DETECTED;
        identity->confidence = (nspid_depth > 1) ? NX_CONFIDENCE_HIGH : NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&identity->evidence, "pid1/identity", NX_STATUS_DETECTED,
                              identity->confidence,
                              "pid 1 of an isolated PID namespace (inode mismatch, "
                              "nspid_depth=%d)",
                              nspid_depth);
        return;
    }

    if (nspid_depth > 1) {
        identity->scope = NX_PID_SCOPE_NAMESPACE_INIT;
        identity->status = NX_STATUS_DETECTED;
        identity->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&identity->evidence, "pid1/identity", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "NSpid nesting shows an isolated PID namespace (inode unreadable)");
        return;
    }

    identity->scope = NX_PID_SCOPE_UNKNOWN;
    identity->status = NX_STATUS_UNKNOWN;
    identity->confidence = NX_CONFIDENCE_NONE;
    (void)nx_evidence_add(&identity->evidence, "pid1/identity", NX_STATUS_UNKNOWN,
                          NX_CONFIDENCE_NONE,
                          "pid namespace identity unreadable and NSpid depth is not enough");
}

nx_error nx_pid1_identity_detect(const char *root, const nx_environment *env,
                                nx_pid1_identity *identity)
{
    char status_text[8192];
    int pid;
    int depth = 0;
    bool ns_is_init = false;
    nx_status ns_status;
    bool container_confirmed;

    if (identity == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_pid1_identity_init(identity);
    pid = (int)getpid();
    identity->pid = pid;
    identity->is_pid1 = (pid == 1);
    (void)nx_evidence_add(&identity->evidence, "process/getpid", NX_STATUS_DETECTED,
                          NX_CONFIDENCE_HIGH, "pid=%d", pid);

    ns_status = nx_namespace_pid_init(root, &ns_is_init);
    identity->namespace_status = ns_status;
    if (ns_status == NX_STATUS_DETECTED) {
        identity->pid_namespace_isolated = !ns_is_init;
        (void)nx_evidence_add(&identity->evidence, "proc/self/ns/pid", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "initial_pid_namespace=%s",
                              ns_is_init ? "yes" : "no");
    } else {
        (void)nx_evidence_add(&identity->evidence, "proc/self/ns/pid", ns_status,
                              NX_CONFIDENCE_NONE, "cannot compare pid namespace inode");
    }

    if (nx_io_read_file(root, "/proc/self/status", status_text, sizeof(status_text), NULL) ==
        NX_OK) {
        depth = (int)nx_io_nspid_depth(status_text);
        if (depth > 0) {
            if (ns_status != NX_STATUS_DETECTED) {
                identity->namespace_status = NX_STATUS_DETECTED;
            }
            identity->pid_namespace_isolated = identity->pid_namespace_isolated || depth > 1;
            (void)nx_evidence_add(&identity->evidence, "proc/self/status", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_LOW, "nspid_depth=%d (corroboration)", depth);
        } else if (ns_status != NX_STATUS_DETECTED) {
            identity->namespace_status = NX_STATUS_UNKNOWN;
            (void)nx_evidence_add(&identity->evidence, "proc/self/status", NX_STATUS_UNKNOWN,
                                  NX_CONFIDENCE_NONE, "NSpid field unavailable");
        }
    } else {
        if (ns_status != NX_STATUS_DETECTED) {
            identity->namespace_status = NX_STATUS_INACCESSIBLE;
        }
        (void)nx_evidence_add(&identity->evidence, "proc/self/status", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_NONE, "cannot read own status");
    }

    container_confirmed = (env != NULL) && env->container.status == NX_STATUS_DETECTED;
    identity->host_pid1_observable =
        !container_confirmed && ns_status == NX_STATUS_DETECTED && ns_is_init && depth <= 1;

    nx_pid1_scope_classify(identity, ns_status, ns_is_init, depth);
    return NX_OK;
}
