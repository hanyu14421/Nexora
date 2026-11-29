#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"
#include "../../src/timer/timer-internal.h"

static bool poll_due(nx_timers *timers, nx_manager *mgr, unsigned timeout, nx_timer_event *event)
{
    return nx_timers_poll(timers, mgr, timeout, event) == NX_OK && event->due;
}

static bool setup_units(const char *root, const char *service_name, const char *exec_start,
                        const char *timer_name, const char *timer_text)
{
    char service[512];
    char file[96];

    (void)snprintf(service, sizeof(service),
                   "[Service]\nType=simple\nExecStart=%s\nTimeoutStopSec=2\nRestart=no\n",
                   exec_start);
    (void)snprintf(file, sizeof(file), "%s.service", service_name);
    if (!nx_tmp_write(root, file, service)) {
        return false;
    }
    (void)snprintf(file, sizeof(file), "%s.timer", timer_name);
    return nx_tmp_write(root, file, timer_text);
}

static long long read_stamp_value(const char *path)
{
    FILE *f = fopen(path, "r");
    long long value = -1;

    if (f == NULL) {
        return -1;
    }
    if (fscanf(f, "%lld", &value) != 1) {
        value = -1;
    }
    (void)fclose(f);
    return value;
}

/* A Persistent calendar trigger is only committed once the Manager accepts the
 * start request. A failed start must leave the on-disk cursor behind so the
 * occurrence can be recovered after a restart. */
static void nx_test_persistent_failed_start_keeps_cursor(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;
    nx_error err;
    uint64_t now = 1000;

    if (!nx_tmp_make(root, sizeof(root), "timerfail") ||
        !nx_tmp_make(state, sizeof(state), "timerfailstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "broken", "/bin/true", "broken",
                         "[Timer]\nOnCalendar=2020-01-01 00:00:00\nPersistent=yes\n"
                         "AccuracySec=0\nUnit=broken\n"));
    (void)snprintf(stamp, sizeof(stamp), "%s/broken.stamp", state);
    NX_CHECK(nx_tmp_write(state, "broken.stamp", "1577750400\n"));
    nx_timers_init(&timers);
    if (nx_timers_load_dir(&timers, root, &diag) != NX_OK) {
        NX_CHECK(false);
        return;
    }
    nx_timers_set_state_dir(&timers, state);

    /* Rejected start: nothing is written, the occurrence stays pending. */
    err = NX_ERR_IO;
    NX_CHECK_INT(nx_timer_commit_after_start(&timers, &timers.units[0],
                                             &timers.runtimes[0], err, now, (time_t)1577750400),
                 0);
    NX_CHECK_INT(read_stamp_value(stamp), 1577750400);
    NX_CHECK(timers.runtimes[0].commit_pending);
    NX_CHECK(timers.runtimes[0].have_last_trigger);
    NX_CHECK(timers.runtimes[0].commit_retry_ms > now);
    /* The retry is throttled rather than immediate. */
    NX_CHECK_INT(nx_timers_next_delay_ms(&timers, 3600000u) >= 1000u, 1);
    (void)event;
}

/* A stamp write failure must stay visible as pending/degraded state instead of
 * being silently consumed; once the directory is writable the retry commits. */
static void nx_test_persistent_stamp_failure_recovers(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;

    if (geteuid() == 0) {
        NX_SKIP("permission-denied stamp path requires a non-root user");
        return;
    }
    if (!nx_tmp_make(root, sizeof(root), "timerdegraded") ||
        !nx_tmp_make(state, sizeof(state), "timerdegradedstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "alive", "/bin/sleep 30", "stampless",
                         "[Timer]\nOnCalendar=2020-01-01 00:00:00\nPersistent=yes\n"
                         "AccuracySec=0\nUnit=alive\n"));
    (void)snprintf(stamp, sizeof(stamp), "%s/stampless.stamp", state);
    NX_CHECK(nx_tmp_write(state, "stampless.stamp", "1577750400\n"));
    nx_manager_init(&mgr);
    nx_timers_init(&timers);
    if (nx_manager_load_dir(&mgr, root, &diag) != NX_OK ||
        nx_timers_load_dir(&timers, root, &diag) != NX_OK) {
        NX_CHECK(false);
        return;
    }
    nx_timers_set_state_dir(&timers, state);
    if (nx_timers_start(&timers, &mgr) != NX_OK) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(chmod(state, 0500), 0);
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK(timers.runtimes[0].commit_pending);
    NX_CHECK(timers.runtimes[0].persistence_degraded);
    NX_CHECK_INT(read_stamp_value(stamp), 1577750400);
    NX_CHECK_INT(chmod(state, 0700), 0);
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 1200, &event), NX_OK);
    NX_CHECK(!timers.runtimes[0].commit_pending);
    NX_CHECK(!timers.runtimes[0].persistence_degraded);
    NX_CHECK(read_stamp_value(stamp) > 1577750400);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


/* The stamp write must not follow a pre-planted symlink at the legacy fixed
 * temp name, and must refuse to rename over a symlinked stamp path. */
static void nx_test_stamp_symlink_is_not_followed(void)
{
    char state[256];
    char victim[320];
    char stamp[320];
    char legacy_tmp[320];
    nx_timers timers;
    nx_timer_unit unit;

    if (!nx_tmp_make(state, sizeof(state), "timersym")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(victim, sizeof(victim), "%s/victim", state);
    (void)snprintf(stamp, sizeof(stamp), "%s/x.stamp", state);
    (void)snprintf(legacy_tmp, sizeof(legacy_tmp), "%s/x.stamp.tmp", state);
    NX_CHECK(nx_tmp_write(state, "victim", "KEEP\n"));
    NX_CHECK_INT(symlink(victim, legacy_tmp), 0);
    NX_CHECK_INT(symlink(victim, stamp), 0);

    memset(&timers, 0, sizeof(timers));
    memset(&unit, 0, sizeof(unit));
    nx_timers_init(&timers);
    (void)snprintf(unit.name, sizeof(unit.name), "x");
    nx_timers_set_state_dir(&timers, state);

    /* A symlinked stamp target is not a commit target. */
    NX_CHECK(!nx_timer_stamp_write(&timers, &unit, 12345));
    NX_CHECK_INT(nx_timer_stamp_read(&timers, &unit, &(time_t){0}), NX_STAMP_INVALID);

    /* Remove the stamp symlink; the legacy fixed temp symlink must stay
     * irrelevant because the writer uses a unique O_EXCL name. */
    NX_CHECK_INT(unlink(stamp), 0);
    NX_CHECK(nx_timer_stamp_write(&timers, &unit, 12345));
    {
        char text[32];
        int fd = open(victim, O_RDONLY);
        ssize_t n;
        NX_REQUIRE(fd >= 0);
        n = read(fd, text, sizeof(text) - 1);
        close(fd);
        NX_CHECK(n >= 0);
        text[n > 0 ? n : 0] = '\0';
        NX_CHECK_STR(text, "KEEP\n");
    }
    {
        time_t value = 0;
        NX_CHECK_INT(nx_timer_stamp_read(&timers, &unit, &value), NX_STAMP_OK);
        NX_CHECK(value == (time_t)12345);
    }
    NX_CHECK_INT(unlink(legacy_tmp), 0);
}

/* The state directory precondition is validated, not assumed: symlinks,
 * foreign ownership and group/world-writable modes are rejected. */
static void nx_test_state_dir_trust_check(void)
{
    char state[256];
    char link[320];

    if (!nx_tmp_make(state, sizeof(state), "timerstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(nx_timer_state_dir_check(state), 0);
    NX_CHECK_INT(chmod(state, 0777), 0);
    NX_CHECK_INT(nx_timer_state_dir_check(state), -1);
    NX_CHECK_INT(chmod(state, 0700), 0);
    (void)snprintf(link, sizeof(link), "%s.link", state);
    NX_CHECK_INT(symlink(state, link), 0);
    NX_CHECK_INT(nx_timer_state_dir_check(link), -1);
    NX_CHECK_INT(unlink(link), 0);
}


static int count_open_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int n = 0;

    if (d == NULL) {
        return -1;
    }
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) {
            n++;
        }
    }
    (void)closedir(d);
    return n;
}

/* Any failed write path must close the temp file descriptor exactly once. A
 * zero RLIMIT_FSIZE makes write() fail with EFBIG, exercising the branch that
 * previously short-circuited before close(). */
static void nx_test_stamp_write_failure_no_fd_leak(void)
{
    char state[256];
    nx_timers timers;
    nx_timer_unit unit;
    struct rlimit old_limit;
    struct rlimit zero;
    int before;
    int after;
    int i;

    if (!nx_tmp_make(state, sizeof(state), "timerleak")) {
        NX_CHECK(false);
        return;
    }
    memset(&timers, 0, sizeof(timers));
    memset(&unit, 0, sizeof(unit));
    nx_timers_init(&timers);
    (void)snprintf(unit.name, sizeof(unit.name), "leak");
    nx_timers_set_state_dir(&timers, state);

    NX_CHECK_INT(getrlimit(RLIMIT_FSIZE, &old_limit), 0);
    zero.rlim_cur = 0;
    zero.rlim_max = old_limit.rlim_max;
    (void)signal(SIGXFSZ, SIG_IGN);
    before = count_open_fds();
    NX_CHECK(before > 0);
    NX_CHECK_INT(setrlimit(RLIMIT_FSIZE, &zero), 0);
    for (i = 0; i < 6; i++) {
        NX_CHECK(!nx_timer_stamp_write(&timers, &unit, 1234));
    }
    after = count_open_fds();
    NX_CHECK_INT(after, before);
    NX_CHECK_INT(setrlimit(RLIMIT_FSIZE, &old_limit), 0);
    (void)signal(SIGXFSZ, SIG_DFL);
    NX_CHECK(nx_timer_stamp_write(&timers, &unit, 1234));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_persistent_failed_start_keeps_cursor);
    NX_RUN(nx_test_persistent_stamp_failure_recovers);
    NX_RUN(nx_test_stamp_symlink_is_not_followed);
    NX_RUN(nx_test_state_dir_trust_check);
    NX_RUN(nx_test_stamp_write_failure_no_fd_leak);
    NX_TEST_END();
}
