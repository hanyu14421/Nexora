#include "nexora/pid1/environment.h"
#include "harness.h"

#include <string.h>

static bool nx_evidence_mentions(const nx_pid1_identity *identity, const char *needle)
{
    for (size_t i = 0; i < identity->evidence.count; i++) {
        if (strstr(identity->evidence.items[i].detail, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static void nx_classify(nx_pid1_identity *identity, bool is_pid1, nx_status ns_status,
                        bool ns_is_init, int depth)
{
    nx_pid1_identity_init(identity);
    identity->is_pid1 = is_pid1;
    nx_pid1_scope_classify(identity, ns_status, ns_is_init, depth);
}

static void nx_test_ordinary_process(void)
{
    nx_pid1_identity identity;

    nx_classify(&identity, false, NX_STATUS_DETECTED, true, 1);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_NOT_PID1);
    NX_CHECK_INT(identity.status, NX_STATUS_DETECTED);
}

static void nx_test_initial_namespace_is_host_init(void)
{
    nx_pid1_identity identity;

    nx_classify(&identity, true, NX_STATUS_DETECTED, true, 1);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_HOST_INIT);
    NX_CHECK_INT(identity.status, NX_STATUS_DETECTED);

    /* NSpid may be unavailable; the inode still decides. */
    nx_classify(&identity, true, NX_STATUS_DETECTED, true, 0);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_HOST_INIT);
}

static void nx_test_isolated_namespace_single_nspid_level(void)
{
    nx_pid1_identity identity;

    /* Container PID 1 can legitimately see a single NSpid level. */
    nx_classify(&identity, true, NX_STATUS_DETECTED, false, 1);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_NAMESPACE_INIT);
    NX_CHECK_INT(identity.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(identity.confidence, NX_CONFIDENCE_MEDIUM);

    nx_classify(&identity, true, NX_STATUS_DETECTED, false, 2);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_NAMESPACE_INIT);
    NX_CHECK_INT(identity.confidence, NX_CONFIDENCE_HIGH);

    nx_classify(&identity, true, NX_STATUS_DETECTED, false, 0);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_NAMESPACE_INIT);
}

static void nx_test_unreadable_inode_without_aux_evidence(void)
{
    nx_pid1_identity identity;

    nx_classify(&identity, true, NX_STATUS_INACCESSIBLE, false, 1);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_UNKNOWN);
    NX_CHECK_INT(identity.status, NX_STATUS_UNKNOWN);

    nx_classify(&identity, true, NX_STATUS_UNKNOWN, false, 0);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_UNKNOWN);
}

static void nx_test_unreadable_inode_uses_nspid_as_fallback(void)
{
    nx_pid1_identity identity;

    nx_classify(&identity, true, NX_STATUS_INACCESSIBLE, false, 3);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_NAMESPACE_INIT);
    NX_CHECK_INT(identity.confidence, NX_CONFIDENCE_MEDIUM);
}

static void nx_test_conflict_is_conservative_and_diagnosed(void)
{
    nx_pid1_identity identity;

    /* Initial inode but NSpid shows nesting: an impossible combination that
     * must not silently pick either side. */
    nx_classify(&identity, true, NX_STATUS_DETECTED, true, 2);
    NX_CHECK_INT(identity.scope, NX_PID_SCOPE_UNKNOWN);
    NX_CHECK_INT(identity.status, NX_STATUS_UNKNOWN);
    NX_CHECK(nx_evidence_mentions(&identity, "conflict"));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_ordinary_process);
    NX_RUN(nx_test_initial_namespace_is_host_init);
    NX_RUN(nx_test_isolated_namespace_single_nspid_level);
    NX_RUN(nx_test_unreadable_inode_without_aux_evidence);
    NX_RUN(nx_test_unreadable_inode_uses_nspid_as_fallback);
    NX_RUN(nx_test_conflict_is_conservative_and_diagnosed);
    NX_TEST_END();
}
