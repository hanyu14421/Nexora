/* Namespace observation.
 *
 * Nexora can only see namespaces reachable through /proc. Isolation relative
 * to an unobservable parent is never asserted; the strongest available claim
 * is "the visible PID namespace is not the initial one" when NSpid shows more
 * than one level. */
#ifndef NEXORA_ENVIRONMENT_NAMESPACE_H
#define NEXORA_ENVIRONMENT_NAMESPACE_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_PID_NS_INIT_INO 0xEFFFFFFCUL

typedef enum {
    NX_NS_PID = 0,
    NX_NS_MOUNT,
    NX_NS_USER,
    NX_NS_NET,
    NX_NS_UTS,
    NX_NS_IPC,
    NX_NS_CGROUP,
    NX_NS_TIME,
    NX_NS_KIND_MAX
} nx_namespace_kind;

typedef struct {
    nx_namespace_kind kind;
    nx_status status;
    unsigned long inode; /* 0 when unreadable */
    bool pid1_comparable;
    unsigned long pid1_inode;
} nx_namespace_entry;

typedef struct {
    nx_status status;
    size_t readable;
    nx_namespace_entry entries[NX_NS_KIND_MAX];
    size_t entry_count;
    /* NSpid depth for the current process: 0 unknown, 1 = single level. */
    int self_nspid_depth;
    int pid1_nspid_depth;
    nx_status pid1_access_status;
    /* Isolated means: observable evidence shows the visible PID namespace is
     * not the initial namespace. */
    bool pid_isolated;
    nx_status pid_isolation_status;
    /* Authoritative check against PID_NS_INIT_INO, independent of NSpid. */
    bool pid_ns_is_init;
    nx_status pid_ns_init_status;
    /* Mount namespace isolation cannot be proven from inside alone; this is
     * DETECTED only when the root mount is container style. */
    nx_status mount_isolation_status;
    nx_evidence_list evidence;
} nx_namespace_info;

const char *nx_namespace_kind_name(nx_namespace_kind kind);

/* Is the visible PID namespace the kernel's initial one?
 *
 * Compares the inode of /proc/self/ns/pid with PID_NS_INIT_INO, mirroring
 * systemd's namespace_is_init(). NSpid depth is not used: it is a weaker,
 * version dependent signal. Returns DETECTED with *is_init set, or
 * INACCESSIBLE / UNKNOWN / ERROR with *is_init false. */
nx_status nx_namespace_pid_init(const char *root, bool *is_init);

/* Parse a /proc/<pid>/ns/<kind> symlink target such as "pid:[4026532395]". */
nx_error nx_parse_ns_link(const char *text, unsigned long *inode, nx_status *status);

nx_error nx_namespace_detect(const char *root, nx_namespace_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_NAMESPACE_H */
