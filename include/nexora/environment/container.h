/* Container detection.
 *
 * Collection (`nx_container_signals_collect`) only observes; classification
 * (`nx_container_classify`) is pure so it can be unit tested with synthetic
 * signal sets instead of needing a real container for every case. */
#ifndef NEXORA_ENVIRONMENT_CONTAINER_H
#define NEXORA_ENVIRONMENT_CONTAINER_H

#include <stdbool.h>

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"
#include "nexora/environment/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_TOKEN_MAX 32

typedef struct {
    bool marker_dockerenv;       /* /.dockerenv */
    bool marker_containerenv;    /* /run/.containerenv */
    bool systemd_container_file; /* /run/systemd/container */
    char systemd_container_value[NX_TOKEN_MAX];
    char pid1_container_env[NX_TOKEN_MAX]; /* container= from /proc/1/environ */
    nx_status pid1_environ_status;
    bool container_init_process; /* pid1 comm looks like a container agent */
    bool known_host_init;        /* pid1 comm looks like a normal init */
    bool overlay_root;
    bool virtiofs_root;          /* virtualized root: sandbox style, not a marker */
    bool container_storage_paths;
    bool overlay_over_container_storage;
    bool cgroup_container_scope;
    int cgroup_scope_depth;
    int self_nspid_depth;        /* 0 = unknown, 1 = single level (corroboration) */
    int pid1_nspid_depth;
    /* Authoritative PID namespace check: inode of /proc/self/ns/pid compared
     * with PID_NS_INIT_INO. Not derivable from NSpid. */
    bool pid_ns_is_init;
    nx_status pid_ns_status;
    nx_status proc1_status;      /* aggregate readability of /proc/1 inputs */
    size_t unreadable_probes;
    size_t total_probes;
} nx_container_signals;

typedef struct {
    nx_container_type type;
    nx_status status;
    nx_confidence confidence;
    bool suspected; /* container-like evidence without a conclusive answer */
    char runtime_token[NX_TOKEN_MAX];
    nx_evidence_list evidence;
} nx_container_info;

typedef struct {
    nx_status status;
    bool nested;
    bool depth_known;
    int observed_depth; /* number of container levels that could be observed */
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_nesting_info;

void nx_container_signals_init(nx_container_signals *signals);

/* Evidence strength helpers, exposed for classification tests. */
size_t nx_container_strong_count(const nx_container_signals *signals);
size_t nx_container_medium_count(const nx_container_signals *signals);

/* Collect read-only signals; evidence is appended to the supplied list. */
nx_error nx_container_signals_collect(const char *root, nx_container_signals *signals,
                                      nx_evidence_list *evidence);

/* Pure classification over collected signals. Appends its reasoning to
 * info->evidence, which must already hold the raw observations. */
void nx_container_classify(const nx_container_signals *signals, nx_container_info *info);

nx_error nx_container_detect(const char *root, nx_container_info *info);

/* Nesting is metadata of a container, never a competing top level answer. */
void nx_nesting_classify(const nx_container_signals *signals, nx_nesting_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_CONTAINER_H */
