#include "nexora/environment/container.h"

#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"

static const char *nx_signal_runtime_token(const nx_container_signals *s)
{
    if (s->pid1_container_env[0] != '\0') {
        return s->pid1_container_env;
    }
    if (s->systemd_container_value[0] != '\0') {
        return s->systemd_container_value;
    }
    return NULL;
}

size_t nx_container_strong_count(const nx_container_signals *s)
{
    size_t strong = 0;

    if (s->pid1_container_env[0] != '\0') {
        strong++;
    }
    if (s->systemd_container_file) {
        strong++;
    }
    /* Markers are forgeable and are only a type hint: they never count as a
     * strong container proof on their own. */
    if (s->pid_ns_status == NX_STATUS_DETECTED && !s->pid_ns_is_init) {
        strong++;
    }
    if (s->overlay_over_container_storage) {
        strong++;
    }
    return strong;
}

size_t nx_container_medium_count(const nx_container_signals *s)
{
    size_t medium = 0;

    if (s->marker_dockerenv) {
        medium++;
    }
    if (s->marker_containerenv) {
        medium++;
    }
    if (s->overlay_root) {
        medium++;
    }
    if (s->virtiofs_root) {
        medium++;
    }
    if (s->container_storage_paths) {
        medium++;
    }
    if (s->cgroup_container_scope) {
        medium++;
    }
    if (s->container_init_process) {
        medium++;
    }
    /* Corroboration only: NSpid is not authoritative when the inode check
     * answered. */
    if (s->pid_ns_status != NX_STATUS_DETECTED && s->self_nspid_depth > 1) {
        medium++;
    }
    return medium;
}

static nx_container_type nx_resolve_type(const nx_container_signals *s)
{
    const char *token = nx_signal_runtime_token(s);
    nx_container_type type = NX_CONTAINER_NONE;

    if (token != NULL) {
        type = nx_container_type_from_token(token);
        if (type != NX_CONTAINER_NONE) {
            return type;
        }
    }
    if (s->marker_dockerenv) {
        return NX_CONTAINER_DOCKER;
    }
    if (s->marker_containerenv) {
        return NX_CONTAINER_PODMAN;
    }
    return NX_CONTAINER_UNKNOWN;
}

void nx_container_classify(const nx_container_signals *s, nx_container_info *info)
{
    size_t strong;
    size_t medium;

    if (s == NULL || info == NULL) {
        return;
    }
    strong = nx_container_strong_count(s);
    medium = nx_container_medium_count(s);

    if (s->pid1_container_env[0] != '\0') {
        (void)snprintf(info->runtime_token, sizeof(info->runtime_token), "%s",
                       s->pid1_container_env);
    } else if (s->systemd_container_value[0] != '\0') {
        (void)snprintf(info->runtime_token, sizeof(info->runtime_token), "%s",
                       s->systemd_container_value);
    } else {
        info->runtime_token[0] = '\0';
    }

    if (strong >= 1) {
        info->status = NX_STATUS_DETECTED;
        info->suspected = false;
        info->type = nx_resolve_type(s);
        info->confidence = (strong >= 2 || medium >= 1 || nx_signal_runtime_token(s) != NULL)
                               ? NX_CONFIDENCE_HIGH
                               : NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "container/conclusion", NX_STATUS_DETECTED,
                              info->confidence, "strong=%zu medium=%zu type=%s", strong, medium,
                              nx_container_type_name(info->type));
        return;
    }

    if (medium >= 2) {
        info->status = NX_STATUS_DETECTED;
        info->suspected = false;
        info->type = nx_resolve_type(s);
        info->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "container/conclusion", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "two independent weak signals agree (medium=%zu)", medium);
        return;
    }

    if (medium == 1) {
        info->status = NX_STATUS_UNKNOWN;
        info->suspected = true;
        info->type = NX_CONTAINER_UNKNOWN;
        info->confidence = NX_CONFIDENCE_LOW;
        (void)nx_evidence_add(&info->evidence, "container/conclusion", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_LOW,
                              "one weak container signal only, cannot conclude");
        return;
    }

    /* No positive container signal was observed. That is only conclusive when
     * every input needed for a negative answer could actually be read. */
    bool inputs_readable = (s->unreadable_probes == 0) &&
                           (s->pid1_environ_status == NX_STATUS_DETECTED ||
                            s->pid1_environ_status == NX_STATUS_NOT_DETECTED) &&
                           (s->proc1_status == NX_STATUS_DETECTED) &&
                           (s->pid_ns_status == NX_STATUS_DETECTED) && !s->virtiofs_root;
    if (inputs_readable) {
        info->status = NX_STATUS_NOT_DETECTED;
        info->suspected = false;
        info->type = NX_CONTAINER_NONE;
        info->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "container/conclusion", NX_STATUS_NOT_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "no container evidence observed, all probes readable and pid "
                              "namespace proven initial");
    } else {
        info->status = NX_STATUS_UNKNOWN;
        info->suspected = true;
        info->type = NX_CONTAINER_UNKNOWN;
        info->confidence = NX_CONFIDENCE_NONE;
        (void)nx_evidence_add(&info->evidence, "container/conclusion", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE,
                              "negative answer not safe: %zu/%zu probes unreadable",
                              s->unreadable_probes, s->total_probes);
    }
}

nx_error nx_container_detect(const char *root, nx_container_info *info)
{
    nx_container_signals signals;
    nx_evidence_list raw;
    nx_error err;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(info, 0, sizeof(*info));
    nx_evidence_init(&info->evidence);
    nx_evidence_init(&raw);

    err = nx_container_signals_collect(root, &signals, &raw);
    if (err != NX_OK) {
        info->status = NX_STATUS_ERROR;
        return err;
    }
    for (size_t i = 0; i < raw.count; i++) {
        (void)nx_evidence_add(&info->evidence, raw.items[i].source, raw.items[i].status,
                              raw.items[i].confidence, "%s", raw.items[i].detail);
    }
    if (raw.dropped > 0) {
        (void)nx_evidence_add(&info->evidence, "evidence/dropped", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "%zu observations dropped", raw.dropped);
    }
    nx_container_classify(&signals, info);
    return NX_OK;
}

void nx_nesting_classify(const nx_container_signals *s, nx_nesting_info *info)
{
    int levels = 0;
    int cgroup_levels;
    int pid_levels = 0;
    size_t strong;
    size_t medium;

    if (s == NULL || info == NULL) {
        return;
    }
    strong = nx_container_strong_count(s);
    medium = nx_container_medium_count(s);
    cgroup_levels = s->cgroup_scope_depth;
    if (s->self_nspid_depth > 1) {
        pid_levels = s->self_nspid_depth - 1;
    }
    if (cgroup_levels > levels) {
        levels = cgroup_levels;
    }
    if (pid_levels > levels) {
        levels = pid_levels;
    }

    if (strong == 0 && medium < 2) {
        info->status = NX_STATUS_NOT_DETECTED;
        info->nested = false;
        info->depth_known = false;
        info->observed_depth = 0;
        info->confidence = (medium == 1) ? NX_CONFIDENCE_NONE : NX_CONFIDENCE_LOW;
        (void)nx_evidence_add(&info->evidence, "nesting/conclusion", NX_STATUS_NOT_DETECTED,
                              info->confidence, "not classified as a container");
        return;
    }

    if (levels >= 2) {
        info->status = NX_STATUS_DETECTED;
        info->nested = true;
        info->depth_known = true;
        info->observed_depth = levels;
        info->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "nesting/conclusion", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "at least %d observed container levels (cgroup=%d pid=%d)", levels,
                              cgroup_levels, pid_levels);
        return;
    }

    /* Exactly one visible level: nested layers cannot be observed from
     * inside, so the answer stays UNKNOWN instead of "not nested". */
    info->status = NX_STATUS_UNKNOWN;
    info->nested = false;
    info->depth_known = false;
    info->observed_depth = 1;
    info->confidence = NX_CONFIDENCE_NONE;
    (void)nx_evidence_add(&info->evidence, "nesting/conclusion", NX_STATUS_UNKNOWN,
                          NX_CONFIDENCE_NONE,
                          "single visible level, parent layers are not observable");
}
