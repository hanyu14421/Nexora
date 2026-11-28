#include "nexora/environment/host-type.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_host_fixture(void)
{
    nx_host_type_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/host-systemd", nx_fixtures());
    NX_CHECK_INT(nx_host_type_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.environment, NX_EXECUTION_HOST);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(info.confidence, NX_CONFIDENCE_HIGH);
}

static void nx_test_container_fixture(void)
{
    nx_host_type_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/container-docker", nx_fixtures());
    NX_CHECK_INT(nx_host_type_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.environment, NX_EXECUTION_CONTAINER);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
}

static void nx_test_empty_is_unknown(void)
{
    nx_host_type_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_host_type_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.environment, NX_EXECUTION_UNKNOWN);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
}

static void nx_test_negative_without_proc1_is_unknown(void)
{
    nx_container_info container;
    nx_container_signals signals;
    nx_host_type_info info;

    memset(&container, 0, sizeof(container));
    nx_evidence_init(&container.evidence);
    container.status = NX_STATUS_NOT_DETECTED;
    container.type = NX_CONTAINER_NONE;
    container.confidence = NX_CONFIDENCE_MEDIUM;

    nx_container_signals_init(&signals);
    signals.proc1_status = NX_STATUS_INACCESSIBLE;

    nx_host_type_info_init(&info);
    nx_host_type_classify(&signals, &container, &info);
    NX_CHECK_INT(info.environment, NX_EXECUTION_UNKNOWN);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK_STR(nx_execution_environment_name(info.environment), "unknown");
}

static void nx_test_suspected_blocks_host(void)
{
    nx_container_info container;
    nx_container_signals signals;
    nx_host_type_info info;

    memset(&container, 0, sizeof(container));
    nx_evidence_init(&container.evidence);
    container.status = NX_STATUS_UNKNOWN;
    container.suspected = true;

    nx_container_signals_init(&signals);
    signals.self_nspid_depth = 1;
    signals.pid1_environ_status = NX_STATUS_NOT_DETECTED;

    nx_host_type_info_init(&info);
    nx_host_type_classify(&signals, &container, &info);
    NX_CHECK_INT(info.environment, NX_EXECUTION_UNKNOWN);
}

static void nx_test_nspid_alone_cannot_prove_host(void)
{
    nx_container_info container;
    nx_container_signals signals;
    nx_host_type_info info;

    memset(&container, 0, sizeof(container));
    nx_evidence_init(&container.evidence);
    container.status = NX_STATUS_NOT_DETECTED;
    container.type = NX_CONTAINER_NONE;

    nx_container_signals_init(&signals);
    signals.self_nspid_depth = 1; /* the old, unreliable shortcut */
    signals.pid1_environ_status = NX_STATUS_NOT_DETECTED;
    signals.proc1_status = NX_STATUS_DETECTED;
    signals.pid_ns_status = NX_STATUS_UNKNOWN;

    nx_host_type_info_init(&info);
    nx_host_type_classify(&signals, &container, &info);
    NX_CHECK_INT(info.environment, NX_EXECUTION_UNKNOWN);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);

    /* With the inode check answering "initial namespace", host is allowed. */
    signals.pid_ns_status = NX_STATUS_DETECTED;
    signals.pid_ns_is_init = true;
    nx_host_type_info_init(&info);
    nx_host_type_classify(&signals, &container, &info);
    NX_CHECK_INT(info.environment, NX_EXECUTION_HOST);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_host_fixture);
    NX_RUN(nx_test_container_fixture);
    NX_RUN(nx_test_empty_is_unknown);
    NX_RUN(nx_test_negative_without_proc1_is_unknown);
    NX_RUN(nx_test_suspected_blocks_host);
    NX_RUN(nx_test_nspid_alone_cannot_prove_host);
    NX_TEST_END();
}
