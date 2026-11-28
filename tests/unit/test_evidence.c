#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#include "harness.h"

static void nx_test_add_and_find(void)
{
    nx_evidence_list list;

    nx_evidence_init(&list);
    NX_CHECK(nx_evidence_add(&list, "proc/1/comm", NX_STATUS_DETECTED, NX_CONFIDENCE_MEDIUM,
                             "comm=%s", "systemd"));
    NX_CHECK_INT(list.count, 1);
    NX_CHECK_STR(list.items[0].detail, "comm=systemd");
    NX_CHECK_STR(list.items[0].source, "proc/1/comm");
    NX_CHECK(nx_evidence_find(&list, "proc/1/comm") != NULL);
    NX_CHECK(nx_evidence_find(&list, "proc/2/comm") == NULL);
}

static void nx_test_status_counts(void)
{
    nx_evidence_list list;

    nx_evidence_init(&list);
    (void)nx_evidence_add(&list, "a", NX_STATUS_DETECTED, NX_CONFIDENCE_LOW, "a");
    (void)nx_evidence_add(&list, "b", NX_STATUS_DETECTED, NX_CONFIDENCE_HIGH, "b");
    (void)nx_evidence_add(&list, "c", NX_STATUS_UNKNOWN, NX_CONFIDENCE_NONE, "c");
    NX_CHECK_INT(nx_evidence_count_status(&list, NX_STATUS_DETECTED), 2);
    NX_CHECK_INT(nx_evidence_count_status(&list, NX_STATUS_UNKNOWN), 1);
    NX_CHECK_INT(nx_evidence_max_confidence(&list, NX_STATUS_DETECTED), NX_CONFIDENCE_HIGH);
    NX_CHECK_INT(nx_evidence_max_confidence(&list, NX_STATUS_UNKNOWN), NX_CONFIDENCE_NONE);
}

static void nx_test_overflow_is_recorded(void)
{
    nx_evidence_list list;
    bool last = true;

    nx_evidence_init(&list);
    for (size_t i = 0; i < NX_EVIDENCE_MAX + 5; i++) {
        last = nx_evidence_add(&list, "probe", NX_STATUS_NOT_DETECTED, NX_CONFIDENCE_LOW, "%zu", i);
    }
    NX_CHECK(!last);
    NX_CHECK_INT(list.count, NX_EVIDENCE_MAX);
    NX_CHECK_INT(list.dropped, 5);
}

static void nx_test_status_vocabulary(void)
{
    NX_CHECK(nx_status_is_conclusive(NX_STATUS_DETECTED));
    NX_CHECK(nx_status_is_conclusive(NX_STATUS_NOT_DETECTED));
    NX_CHECK(!nx_status_is_conclusive(NX_STATUS_UNKNOWN));
    NX_CHECK(!nx_status_is_conclusive(NX_STATUS_INACCESSIBLE));
    NX_CHECK(!nx_status_is_conclusive(NX_STATUS_ERROR));
    NX_CHECK_STR(nx_status_name(NX_STATUS_INACCESSIBLE), "inaccessible");
    NX_CHECK_STR(nx_confidence_name(NX_CONFIDENCE_MEDIUM), "medium");
    NX_CHECK_STR(nx_error_name(NX_ERR_PERMISSION), "permission-denied");
    NX_CHECK_INT(nx_status_from_error(NX_ERR_PERMISSION), NX_STATUS_INACCESSIBLE);
    NX_CHECK_INT(nx_status_from_error(NX_ERR_NOT_FOUND), NX_STATUS_NOT_DETECTED);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_add_and_find);
    NX_RUN(nx_test_status_counts);
    NX_RUN(nx_test_overflow_is_recorded);
    NX_RUN(nx_test_status_vocabulary);
    NX_TEST_END();
}
