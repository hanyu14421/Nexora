#include "nexora/environment/container.h"
#include "nexora/environment/cgroup.h"
#include "nexora/environment/runtime.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_fixture_docker(void)
{
    nx_container_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/container-docker", nx_fixtures());
    NX_CHECK_INT(nx_container_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(info.type, NX_CONTAINER_DOCKER);
    NX_CHECK_INT(info.confidence, NX_CONFIDENCE_HIGH);
    NX_CHECK(!info.suspected);
    NX_CHECK(info.evidence.count > 0);
}

static void nx_test_fixture_host_negative(void)
{
    nx_container_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/host-systemd", nx_fixtures());
    NX_CHECK_INT(nx_container_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_NOT_DETECTED);
    NX_CHECK_INT(info.type, NX_CONTAINER_NONE);
    NX_CHECK_INT(info.confidence, NX_CONFIDENCE_MEDIUM);
    NX_CHECK(!info.suspected);
}

static void nx_test_fixture_empty_unknown(void)
{
    nx_container_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_container_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK(info.suspected);
    NX_CHECK_INT(info.type, NX_CONTAINER_UNKNOWN);
}

static void nx_test_fixture_nested_runtime_token(void)
{
    nx_container_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/nested-docker", nx_fixtures());
    NX_CHECK_INT(nx_container_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_STR(info.runtime_token, "docker");
}

static void nx_test_hybrid_scope_uses_all_membership_paths(void)
{
    nx_container_signals signals;
    nx_evidence_list evidence;
    char root[512];

    nx_container_signals_init(&signals);
    nx_evidence_init(&evidence);
    (void)snprintf(root, sizeof(root), "%s/cgroup-hybrid-order", nx_fixtures());
    NX_CHECK_INT(nx_container_signals_collect(root, &signals, &evidence), NX_OK);
    /* The first membership line is an ordinary v1 session; the later unified
     * entry carries the container scope and must contribute the depth. */
    NX_CHECK_INT(signals.cgroup_scope_depth, 1);
    NX_CHECK(signals.cgroup_container_scope);
}

static void nx_test_runtime_uses_all_paths_and_component_boundaries(void)
{
    nx_container_signals signals;
    nx_cgroup_info cg;
    nx_runtime_info info;
    char root[512];

    nx_container_signals_init(&signals);
    nx_cgroup_info_init(&cg);
    nx_runtime_info_init(&info);
    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    (void)snprintf(cg.self_path, sizeof(cg.self_path), "/user.slice/session.scope");
    (void)snprintf(cg.v1_self_entries[0].path, sizeof(cg.v1_self_entries[0].path),
                   "/system.slice/libpod-abc.scope");
    cg.v1_self_stored = 1;
    NX_CHECK_INT(nx_runtime_detect(root, &signals, &cg, &info), NX_OK);
    NX_CHECK_INT(info.runtime, NX_RUNTIME_PODMAN);

    nx_runtime_info_init(&info);
    cg.v1_self_stored = 0;
    (void)snprintf(cg.self_path, sizeof(cg.self_path), "/system.slice/mydockerproxy.scope");
    NX_CHECK_INT(nx_runtime_detect(root, &signals, &cg, &info), NX_OK);
    NX_CHECK_INT(info.runtime, NX_RUNTIME_NONE);

    /* A Kubernetes v2 hint must not stop the scan before a concrete v1
     * runtime token is found. */
    nx_runtime_info_init(&info);
    cg.self_declares_v2 = true;
    (void)snprintf(cg.self_v2_path, sizeof(cg.self_v2_path),
                   "/kubepods/burstable/pod1/abc");
    (void)snprintf(cg.self_path, sizeof(cg.self_path), "/docker/abc");
    (void)snprintf(cg.v1_self_entries[0].path, sizeof(cg.v1_self_entries[0].path),
                   "/docker/abc");
    cg.v1_self_stored = 1;
    NX_CHECK_INT(nx_runtime_detect(root, &signals, &cg, &info), NX_OK);
    NX_CHECK_INT(info.runtime, NX_RUNTIME_DOCKER);

    /* Only a Kubernetes hint remains: report UNKNOWN, not DETECTED. */
    nx_runtime_info_init(&info);
    cg.v1_self_stored = 0;
    (void)snprintf(cg.self_path, sizeof(cg.self_path), "/kubepods/burstable/pod1");
    NX_CHECK_INT(nx_runtime_detect(root, &signals, &cg, &info), NX_OK);
    NX_CHECK_INT(info.runtime, NX_RUNTIME_UNKNOWN);
    NX_CHECK_INT(info.runtime_status, NX_STATUS_UNKNOWN);
}

static void nx_test_synthetic_signals(void)
{
    nx_container_info info;
    nx_container_signals signals;

    nx_container_signals_init(&signals);
    memset(&info, 0, sizeof(info));
    nx_evidence_init(&info.evidence);

    signals.overlay_root = true;
    nx_container_classify(&signals, &info);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK(info.suspected);

    nx_evidence_init(&info.evidence);
    signals.cgroup_container_scope = true;
    signals.cgroup_scope_depth = 1;
    nx_container_classify(&signals, &info);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(info.confidence, NX_CONFIDENCE_MEDIUM);

    nx_evidence_init(&info.evidence);
    nx_container_signals_init(&signals);
    (void)snprintf(signals.pid1_container_env, sizeof(signals.pid1_container_env), "podman");
    nx_container_classify(&signals, &info);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(info.type, NX_CONTAINER_PODMAN);
    NX_CHECK_INT(info.confidence, NX_CONFIDENCE_HIGH);

    nx_evidence_init(&info.evidence);
    nx_container_signals_init(&signals);
    nx_container_classify(&signals, &info);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK(info.suspected);

    /* A single forgeable marker file is a type hint, never a container proof. */
    nx_evidence_init(&info.evidence);
    nx_container_signals_init(&signals);
    signals.marker_dockerenv = true;
    nx_container_classify(&signals, &info);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK(info.suspected);
    NX_CHECK_INT(info.type, NX_CONTAINER_UNKNOWN);

    nx_evidence_init(&info.evidence);
    nx_container_signals_init(&signals);
    signals.self_nspid_depth = 1;
    signals.pid1_environ_status = NX_STATUS_NOT_DETECTED;
    signals.proc1_status = NX_STATUS_DETECTED;
    signals.pid_ns_status = NX_STATUS_DETECTED;
    signals.pid_ns_is_init = true;
    signals.unreadable_probes = 0;
    signals.total_probes = 10;
    nx_container_classify(&signals, &info);
    NX_CHECK_INT(info.status, NX_STATUS_NOT_DETECTED);
    NX_CHECK_INT(info.type, NX_CONTAINER_NONE);
}

static void nx_test_nesting(void)
{
    nx_nesting_info nesting;
    nx_container_signals signals;

    nx_container_signals_init(&signals);
    signals.cgroup_container_scope = true;
    signals.cgroup_scope_depth = 2;
    signals.marker_dockerenv = true;
    memset(&nesting, 0, sizeof(nesting));
    nx_evidence_init(&nesting.evidence);
    nx_nesting_classify(&signals, &nesting);
    NX_CHECK_INT(nesting.status, NX_STATUS_DETECTED);
    NX_CHECK(nesting.nested);
    NX_CHECK_INT(nesting.observed_depth, 2);

    nx_container_signals_init(&signals);
    signals.marker_dockerenv = true;
    signals.cgroup_container_scope = true;
    signals.cgroup_scope_depth = 1;
    nx_evidence_init(&nesting.evidence);
    nx_nesting_classify(&signals, &nesting);
    NX_CHECK_INT(nesting.status, NX_STATUS_UNKNOWN);
    NX_CHECK(!nesting.nested);
    NX_CHECK_INT(nesting.observed_depth, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_fixture_docker);
    NX_RUN(nx_test_fixture_host_negative);
    NX_RUN(nx_test_fixture_empty_unknown);
    NX_RUN(nx_test_fixture_nested_runtime_token);
    NX_RUN(nx_test_hybrid_scope_uses_all_membership_paths);
    NX_RUN(nx_test_runtime_uses_all_paths_and_component_boundaries);
    NX_RUN(nx_test_synthetic_signals);
    NX_RUN(nx_test_nesting);
    NX_TEST_END();
}
