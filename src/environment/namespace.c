#include "nexora/environment/namespace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nexora/common/io.h"
#include "nexora/environment/mountinfo.h"

typedef struct {
    nx_namespace_kind kind;
    const char *name;
} nx_ns_name;

static const nx_ns_name NX_NS_NAMES[] = {
    {NX_NS_PID, "pid"},     {NX_NS_MOUNT, "mnt"}, {NX_NS_USER, "user"},
    {NX_NS_NET, "net"},     {NX_NS_UTS, "uts"},   {NX_NS_IPC, "ipc"},
    {NX_NS_CGROUP, "cgroup"}, {NX_NS_TIME, "time"},
};

const char *nx_namespace_kind_name(nx_namespace_kind kind)
{
    for (size_t i = 0; i < sizeof(NX_NS_NAMES) / sizeof(NX_NS_NAMES[0]); i++) {
        if (NX_NS_NAMES[i].kind == kind) {
            return NX_NS_NAMES[i].name;
        }
    }
    return "unknown";
}

nx_error nx_parse_ns_link(const char *text, unsigned long *inode, nx_status *status)
{
    const char *open;
    const char *close;
    char digits[32];
    size_t len;

    if (status != NULL) {
        *status = NX_STATUS_UNKNOWN;
    }
    if (text == NULL || inode == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *inode = 0;
    open = strchr(text, '[');
    close = strrchr(text, ']');
    if (open == NULL || close == NULL || close <= open + 1) {
        if (status != NULL) {
            *status = NX_STATUS_UNKNOWN;
        }
        return NX_ERR_PARSE;
    }
    len = (size_t)(close - open - 1);
    if (len >= sizeof(digits)) {
        if (status != NULL) {
            *status = NX_STATUS_UNKNOWN;
        }
        return NX_ERR_PARSE;
    }
    memcpy(digits, open + 1, len);
    digits[len] = '\0';
    for (size_t i = 0; i < len; i++) {
        if (digits[i] < '0' || digits[i] > '9') {
            if (status != NULL) {
                *status = NX_STATUS_UNKNOWN;
            }
            return NX_ERR_PARSE;
        }
    }
    *inode = (unsigned long)strtoul(digits, NULL, 10);
    if (status != NULL) {
        *status = NX_STATUS_DETECTED;
    }
    return NX_OK;
}

static void nx_probe_ns(const char *root, const char *pid_dir, nx_namespace_entry *entry,
                        nx_evidence_list *evidence, bool compare_pid1)
{
    char path[128];
    char target[128];
    nx_status link_status;

    entry->status = NX_STATUS_UNKNOWN;
    entry->inode = 0;
    entry->pid1_comparable = false;
    entry->pid1_inode = 0;

    (void)snprintf(path, sizeof(path), "/proc/%s/ns/%s", pid_dir,
                   nx_namespace_kind_name(entry->kind));
    nx_error err = nx_io_read_link(root, path, target, sizeof(target));
    if (err != NX_OK) {
        entry->status = nx_status_from_error(err);
        (void)nx_evidence_add(evidence, path, entry->status, NX_CONFIDENCE_LOW, "%s-%s",
                              nx_error_name(err), nx_namespace_kind_name(entry->kind));
        return;
    }
    if (nx_parse_ns_link(target, &entry->inode, &link_status) != NX_OK) {
        entry->status = link_status;
        (void)nx_evidence_add(evidence, path, entry->status, NX_CONFIDENCE_LOW,
                              "unparsable link=%s", target);
        return;
    }
    entry->status = NX_STATUS_DETECTED;
    (void)nx_evidence_add(evidence, path, entry->status, NX_CONFIDENCE_HIGH,
                          "%s=%lu", nx_namespace_kind_name(entry->kind), entry->inode);

    if (!compare_pid1) {
        return;
    }
    (void)snprintf(path, sizeof(path), "/proc/1/ns/%s", nx_namespace_kind_name(entry->kind));
    if (nx_io_read_link(root, path, target, sizeof(target)) == NX_OK) {
        unsigned long pid1_inode = 0;
        if (nx_parse_ns_link(target, &pid1_inode, &link_status) == NX_OK) {
            entry->pid1_comparable = true;
            entry->pid1_inode = pid1_inode;
            (void)nx_evidence_add(evidence, path, NX_STATUS_DETECTED, NX_CONFIDENCE_MEDIUM,
                                  "%s=%lu shared_with_self=%s",
                                  nx_namespace_kind_name(entry->kind), pid1_inode,
                                  pid1_inode == entry->inode ? "yes" : "no");
        }
    }
}

static int nx_read_nspid_depth(const char *root, const char *status_path, nx_status *status){
    char text[4096];
    size_t depth;

    if (nx_io_read_file(root, status_path, text, sizeof(text), NULL) != NX_OK) {
        if (status != NULL) {
            *status = NX_STATUS_INACCESSIBLE;
        }
        return 0;
    }
    depth = nx_io_nspid_depth(text);
    if (status != NULL) {
        *status = (depth > 0) ? NX_STATUS_DETECTED : NX_STATUS_UNKNOWN;
    }
    return (int)depth;
}

nx_status nx_namespace_pid_init(const char *root, bool *is_init)
{
    char target[128];
    unsigned long inode = 0;
    nx_status link_status = NX_STATUS_UNKNOWN;
    nx_error err;

    if (is_init == NULL) {
        return NX_STATUS_UNKNOWN;
    }
    *is_init = false;
    err = nx_io_read_link(root, "/proc/self/ns/pid", target, sizeof(target));
    if (err != NX_OK) {
        return nx_status_from_error(err);
    }
    if (nx_parse_ns_link(target, &inode, &link_status) != NX_OK) {
        return NX_STATUS_UNKNOWN;
    }
    *is_init = (inode == NX_PID_NS_INIT_INO);
    return NX_STATUS_DETECTED;
}

nx_error nx_namespace_detect(const char *root, nx_namespace_info *info)
{
    char target[128];
    char mount_text[16384];
    nx_mountinfo_info mounts;
    nx_status depth_status = NX_STATUS_UNKNOWN;
    bool any_error = false;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(info, 0, sizeof(*info));
    nx_evidence_init(&info->evidence);
    info->pid1_access_status = NX_STATUS_UNKNOWN;

    info->entry_count = sizeof(NX_NS_NAMES) / sizeof(NX_NS_NAMES[0]);
    for (size_t i = 0; i < info->entry_count; i++) {
        info->entries[i].kind = NX_NS_NAMES[i].kind;
        nx_probe_ns(root, "self", &info->entries[i], &info->evidence, true);
        if (info->entries[i].status == NX_STATUS_DETECTED) {
            info->readable++;
        } else if (info->entries[i].status != NX_STATUS_NOT_DETECTED) {
            any_error = true;
        }
    }

    if (info->entries[0].pid1_comparable) {
        info->pid1_access_status = NX_STATUS_DETECTED;
    } else {
        nx_error link_err = nx_io_read_link(root, "/proc/1/ns/pid", target, sizeof(target));
        if (link_err == NX_OK) {
            info->pid1_access_status = NX_STATUS_UNKNOWN;
        } else {
            info->pid1_access_status = nx_status_from_error(link_err);
        }
    }

    info->self_nspid_depth = nx_read_nspid_depth(root, "/proc/self/status", &depth_status);
    info->pid1_nspid_depth = nx_read_nspid_depth(root, "/proc/1/status", &info->pid1_access_status);
    if (info->pid1_access_status == NX_STATUS_DETECTED) {
        (void)nx_evidence_add(&info->evidence, "proc/1/status", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM, "nspid_depth=%d",
                              info->pid1_nspid_depth);
    }
    if (info->self_nspid_depth >= 1) {
        (void)nx_evidence_add(&info->evidence, "proc/self/status", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM, "nspid_depth=%d", info->self_nspid_depth);
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/self/status", depth_status,
                              NX_CONFIDENCE_NONE, "NSpid field unavailable");
    }

    /* The initial PID namespace has a fixed inode; NSpid depth alone is only
     * corroboration and can never prove "we are in the initial namespace". */
    info->pid_ns_init_status = nx_namespace_pid_init(root, &info->pid_ns_is_init);
    if (info->pid_ns_init_status == NX_STATUS_DETECTED) {
        (void)nx_evidence_add(&info->evidence, "proc/self/ns/pid", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "initial_pid_namespace=%s",
                              info->pid_ns_is_init ? "yes" : "no");
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/self/ns/pid",
                              info->pid_ns_init_status, NX_CONFIDENCE_NONE,
                              "cannot compare pid namespace inode");
    }

    if (info->pid_ns_init_status == NX_STATUS_DETECTED) {
        info->pid_isolated = !info->pid_ns_is_init;
        info->pid_isolation_status =
            info->pid_isolated ? NX_STATUS_DETECTED : NX_STATUS_NOT_DETECTED;
        if (info->self_nspid_depth > 1 && info->pid_ns_is_init) {
            info->pid_isolation_status = NX_STATUS_UNKNOWN; /* contradictory */
        }
    } else if (info->self_nspid_depth > 1) {
        info->pid_isolated = true;
        info->pid_isolation_status = NX_STATUS_DETECTED;
        (void)nx_evidence_add(&info->evidence, "namespace/conclusion", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW,
                              "NSpid nesting shows an isolated pid namespace (inode unreadable)");
    } else {
        info->pid_isolated = false;
        info->pid_isolation_status = depth_status;
    }

    nx_mountinfo_info_init(&mounts);
    if (nx_io_read_file(root, "/proc/self/mountinfo", mount_text, sizeof(mount_text), NULL) ==
        NX_OK) {
        (void)nx_mountinfo_parse(mount_text, &mounts);
        if (mounts.root_overlay) {
            info->mount_isolation_status = NX_STATUS_DETECTED;
            (void)nx_evidence_add(&info->evidence, "mountinfo/root", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM, "root fs is an overlay mount");
        } else {
            info->mount_isolation_status = NX_STATUS_UNKNOWN;
            (void)nx_evidence_add(&info->evidence, "mountinfo/root", NX_STATUS_UNKNOWN,
                                  NX_CONFIDENCE_NONE,
                                  "root fs type=%s does not prove mount isolation",
                                  mounts.root_fstype);
        }
        if (!mounts.root_mounted) {            info->mount_isolation_status = NX_STATUS_UNKNOWN;
        }
    } else {
        info->mount_isolation_status = NX_STATUS_INACCESSIBLE;
        (void)nx_evidence_add(&info->evidence, "proc/self/mountinfo", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_LOW, "cannot read mount table");
    }

    if (info->readable == 0) {
        info->status = NX_STATUS_INACCESSIBLE;
    } else if (any_error || info->pid1_access_status == NX_STATUS_INACCESSIBLE) {
        info->status = NX_STATUS_UNKNOWN;
    } else {
        info->status = NX_STATUS_DETECTED;
    }
    return NX_OK;
}
