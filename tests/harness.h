/* Minimal test harness.
 *
 * One binary per test file, no external dependency. A failed check prints the
 * expression and source line and makes the process exit non-zero, so CTest
 * reports it without any parsing tricks. */
#ifndef NEXORA_TESTS_HARNESS_H
#define NEXORA_TESTS_HARNESS_H

#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static int nx_test_failures = 0;
static int nx_test_checks = 0;
static int nx_test_skips __attribute__((unused)) = 0;
static int nx_run_skipped __attribute__((unused)) = 0;
static const char *nx_skip_reason __attribute__((unused)) = "";

#define NX_SKIP(reason)                                                                 \
    do {                                                                                \
        nx_run_skipped = 1;                                                             \
        nx_skip_reason = (reason);                                                     \
    } while (0)

#define NX_CHECK(cond)                                                                  \
    do {                                                                                \
        nx_test_checks++;                                                               \
        if (!(cond)) {                                                                  \
            nx_test_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);             \
        }                                                                               \
    } while (0)

#define NX_CHECK_INT(actual, expected)                                                  \
    do {                                                                                \
        long long nx_a = (long long)(actual);                                           \
        long long nx_e = (long long)(expected);                                         \
        nx_test_checks++;                                                               \
        if (nx_a != nx_e) {                                                             \
            nx_test_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d  %s == %s (%lld != %lld)\n", __FILE__,          \
                    __LINE__, #actual, #expected, nx_a, nx_e);                          \
        }                                                                               \
    } while (0)

/* Preconditions such as pipe()/fork() that make later descriptors valid.
 * Unlike NX_CHECK, these stop the process so static analyzers can see that
 * the failure path never falls through into descriptor use. */
#define NX_REQUIRE(cond)                                                                \
    do {                                                                                \
        nx_test_checks++;                                                               \
        if (!(cond)) {                                                                  \
            nx_test_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);             \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

#define NX_REQUIRE_INT(actual, expected)                                                \
    do {                                                                                \
        long long nx_a = (long long)(actual);                                           \
        long long nx_e = (long long)(expected);                                         \
        nx_test_checks++;                                                               \
        if (nx_a != nx_e) {                                                             \
            nx_test_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d  %s == %s (%lld != %lld)\n", __FILE__,          \
                    __LINE__, #actual, #expected, nx_a, nx_e);                          \
            exit(1);                                                                    \
        }                                                                               \
    } while (0)

#define NX_CHECK_STR(actual, expected)                                                  \
    do {                                                                                \
        const char *nx_s = (actual);                                                    \
        nx_test_checks++;                                                               \
        if (nx_s == NULL || strcmp(nx_s, (expected)) != 0) {                            \
            nx_test_failures++;                                                         \
            fprintf(stderr, "FAIL %s:%d  %s == \"%s\" (got \"%s\")\n", __FILE__,        \
                    __LINE__, #actual, (expected), nx_s != NULL ? nx_s : "NULL");       \
        }                                                                               \
    } while (0)

#define NX_RUN(fn)                                                                      \
    do {                                                                                \
        int nx_before = nx_test_failures;                                               \
        nx_run_skipped = 0;                                                            \
        nx_skip_reason = "";                                                           \
        fn();                                                                           \
        if (nx_run_skipped) {                                                           \
            nx_test_skips++;                                                            \
            printf("[skip] %s: %s\n", #fn, nx_skip_reason);                            \
        } else {                                                                        \
            printf("%s %s\n",                                                          \
                   (nx_test_failures == nx_before) ? "[ ok ]" : "[fail]", #fn);          \
        }                                                                               \
    } while (0)

#define NX_TEST_BEGIN()                                                                 \
    do {                                                                                \
        nx_test_failures = 0;                                                           \
        nx_test_checks = 0;                                                             \
    } while (0)

#define NX_TEST_END()                                                                   \
    do {                                                                                \
        printf("%d checks, %d failures, %d skips\n", nx_test_checks,                    \
               nx_test_failures, nx_test_skips);                                        \
        if (nx_test_failures != 0) {                                                    \
            return 1;                                                                   \
        }                                                                               \
        if (nx_test_skips != 0 && getenv("NX_CTEST") != NULL) {                         \
            return 77;                                                                  \
        }                                                                               \
        return 0;                                                                       \
    } while (0)

#endif /* NEXORA_TESTS_HARNESS_H */
