#define _POSIX_C_SOURCE 200809L

#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Timer unit scheduling through the public parser, collection and Manager
 * start-request path. Fixed fixtures avoid arbitrary unit names and never
 * touch internal Manager or Timer records. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    char dir[280];
    char a_timer[320];
    char b_timer[320];
    char a_service[320];
    char b_service[320];
} timer_fixture;

static bool write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) return false;
    if (fputs(text, f) == EOF || fclose(f) != 0) return false;
    return true;
}

static bool make_fixture(timer_fixture *fx, const char *a_timer_text,
                         const char *b_timer_text)
{
    char value[640];
    (void)snprintf(fx->dir, sizeof(fx->dir), "/tmp/nexora-timer-unit-fuzz-XXXXXX");
    if (mkdtemp(fx->dir) == NULL) return false;
    (void)snprintf(fx->a_service, sizeof(fx->a_service), "%s/a.service", fx->dir);
    (void)snprintf(fx->b_service, sizeof(fx->b_service), "%s/b.service", fx->dir);
    (void)snprintf(fx->a_timer, sizeof(fx->a_timer), "%s/a.timer", fx->dir);
    (void)snprintf(fx->b_timer, sizeof(fx->b_timer), "%s/b.timer", fx->dir);
    (void)snprintf(value, sizeof(value),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 1\n"
                   "TimeoutStopSec=2\nRestart=no\n");
    if (!write_file(fx->a_service, value) || !write_file(fx->b_service, value)) return false;
    if (!write_file(fx->a_timer, a_timer_text)) return false;
    if (b_timer_text != NULL && !write_file(fx->b_timer, b_timer_text)) return false;
    return true;
}

static void remove_fixture(timer_fixture *fx, bool with_b)
{
    (void)unlink(fx->a_timer);
    (void)unlink(fx->a_service);
    if (with_b) {
        (void)unlink(fx->b_timer);
        (void)unlink(fx->b_service);
    }
    (void)rmdir(fx->dir);
}

static int setup(timer_fixture *fx, nx_manager *mgr, nx_timers *timers,
                 const char *a_text, const char *b_text)
{
    nx_unit_diag diag;
    if (!make_fixture(fx, a_text, b_text)) return -1;
    nx_manager_init(mgr);
    nx_timers_init(timers);
    if (nx_manager_load_dir(mgr, fx->dir, &diag) != NX_OK ||
        nx_timers_load_dir(timers, fx->dir, &diag) != NX_OK ||
        nx_timers_start(timers, mgr) != NX_OK) {
        (void)nx_manager_shutdown(mgr);
        remove_fixture(fx, b_text != NULL);
        return -1;
    }
    return 0;
}

static void teardown(timer_fixture *fx, nx_manager *mgr, nx_timers *timers, bool with_b)
{
    (void)nx_timers_stop_with_manager(timers, mgr);
    (void)nx_manager_shutdown(mgr);
    remove_fixture(fx, with_b);
}

static int run_boot(void)
{
    timer_fixture fx;
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    int rc;
    if (setup(&fx, &mgr, &timers,
              "[Timer]\nOnBootSec=0\nAccuracySec=0\nUnit=a.service\n", NULL) != 0) return -1;
    rc = nx_timers_poll_async(&timers, &mgr, 0, &event);
    if (rc != NX_OK || !event.due || strcmp(event.service, "a") != 0) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    teardown(&fx, &mgr, &timers, false);
    return 0;
}

static int run_active(void)
{
    timer_fixture fx;
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    if (setup(&fx, &mgr, &timers,
              "[Timer]\nOnActiveSec=10ms\nAccuracySec=0\nUnit=a.service\n", NULL) != 0) return -1;
    if (nx_timers_poll_async(&timers, &mgr, 60, &event) != NX_OK || !event.due ||
        strcmp(event.service, "a") != 0) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    teardown(&fx, &mgr, &timers, false);
    return 0;
}

static int run_unit_active(void)
{
    timer_fixture fx;
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    if (setup(&fx, &mgr, &timers,
              "[Timer]\nOnUnitActiveSec=0\nAccuracySec=0\nUnit=a.service\n", NULL) != 0) {
        return -1;
    }
    if (nx_manager_start(&mgr, "a") != NX_OK) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    if (nx_timers_poll_async(&timers, &mgr, 0, &event) != NX_OK || !event.due ||
        strcmp(event.service, "a") != 0) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    teardown(&fx, &mgr, &timers, false);
    return 0;
}

static int run_calendar_not_due(void)
{
    timer_fixture fx;
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    if (setup(&fx, &mgr, &timers,
              "[Timer]\nOnCalendar=daily\nAccuracySec=0\nUnit=a.service\n", NULL) != 0) return -1;
    if (nx_timers_next_delay_ms(&timers, 1000) == 0 ||
        nx_timers_poll_async(&timers, &mgr, 0, &event) != NX_OK || event.due) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    teardown(&fx, &mgr, &timers, false);
    return 0;
}

static int run_two_due(void)
{
    timer_fixture fx;
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event first;
    nx_timer_event second;
    if (setup(&fx, &mgr, &timers,
              "[Timer]\nOnBootSec=0\nAccuracySec=0\nUnit=a.service\n",
              "[Timer]\nOnBootSec=0\nAccuracySec=0\nUnit=b.service\n") != 0) return -1;
    if (nx_timers_poll_async(&timers, &mgr, 0, &first) != NX_OK || !first.due) {
        teardown(&fx, &mgr, &timers, true);
        return -1;
    }
    if (nx_timers_poll_async(&timers, &mgr, 0, &second) != NX_OK || !second.due ||
        strcmp(first.service, second.service) == 0) {
        teardown(&fx, &mgr, &timers, true);
        return -1;
    }
    teardown(&fx, &mgr, &timers, true);
    return 0;
}

static int run_stop_restart(void)
{
    timer_fixture fx;
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    if (setup(&fx, &mgr, &timers,
              "[Timer]\nOnBootSec=0\nAccuracySec=0\nUnit=a.service\n", NULL) != 0) return -1;
    if (nx_timers_poll_async(&timers, &mgr, 0, &event) != NX_OK || !event.due ||
        nx_timers_stop_with_manager(&timers, &mgr) != NX_OK) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    if (nx_timers_poll_async(&timers, &mgr, 0, &event) != NX_ERR_INVALID_ARGUMENT ||
        nx_timers_start(&timers, &mgr) != NX_OK ||
        nx_timers_poll_async(&timers, &mgr, 0, &event) != NX_OK || !event.due) {
        teardown(&fx, &mgr, &timers, false);
        return -1;
    }
    teardown(&fx, &mgr, &timers, false);
    return 0;
}

static int run_mode(unsigned mode)
{
    switch (mode) {
    case 0: return run_boot();
    case 1: return run_active();
    case 2: return run_unit_active();
    case 3: return run_calendar_not_due();
    case 4: return run_two_due();
    case 5: return run_stop_restart();
    default: return -1;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1u) return 0;
    if (run_mode(data[0] % 6u) != 0) __builtin_trap();
    return 0;
}
