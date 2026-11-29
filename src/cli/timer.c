#define _POSIX_C_SOURCE 200809L

#include "frontends.h"
#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"

#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(const char *argv0)
{
    (void)fprintf(stderr, "usage: %s <unit-dir> [state-dir]\n"
                          "Loads *.timer and *.service, computes due times, and starts services "
                          "through the Service Manager. Foreground only.\n",
                  argv0);
}

int nx_timer_cli(int argc, char **argv)
{
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;
    nx_error err;
    struct sigaction sa;
    const char *state_dir = NULL;

    if (argc < 2 || argc > 3) {
        usage(argv[0]);
        return 2;
    }
    if (argc == 3) {
        state_dir = argv[2];
    } else {
        state_dir = getenv("NX_TIMER_STATE_DIR");
    }
    nx_manager_init(&mgr);
    nx_timers_init(&timers);
    err = nx_manager_load_dir(&mgr, argv[1], &diag);
    if (err != NX_OK) {
        (void)fprintf(stderr, "service load failed: %s (line %d)\n", nx_unit_diag_message(&diag),
                      diag.line);
        return 1;
    }
    err = nx_timers_load_dir(&timers, argv[1], &diag);
    if (err != NX_OK) {
        (void)fprintf(stderr, "timer load failed: %s (line %d)\n", nx_unit_diag_message(&diag),
                      diag.line);
        return 1;
    }
    if (state_dir != NULL) {
        nx_timers_set_state_dir(&timers, state_dir);
    }
    err = nx_timers_start(&timers, &mgr);
    if (err != NX_OK) {
        (void)fprintf(stderr, "timer start failed: %s\n", nx_timers_error(&timers));
        return 1;
    }
    (void)printf("timers loaded: %zu\n", timers.unit_count);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    while (!g_stop) {
        nx_timer_event event;

        (void)nx_manager_poll(&mgr, 0);
        err = nx_timers_poll(&timers, &mgr, 100, &event);
        if (err != NX_OK) {
            (void)fprintf(stderr, "timer poll failed: %s\n", nx_timers_error(&timers));
            break;
        }
        if (!event.due) {
            continue;
        }
        if (event.error != NX_OK) {
            (void)fprintf(stderr, "timer could not start %s: %s (%s)\n", event.service,
                          nx_error_name(event.error), nx_manager_error_message(&mgr));
        } else {
            (void)printf("timer fired %s state=%s\n", event.service,
                         nx_service_state_name(nx_manager_state(&mgr, event.service)));
        }
    }
    (void)nx_manager_shutdown(&mgr);
    return 0;
}

#ifdef NX_FRONTEND_STANDALONE
int main(int argc, char **argv)
{
    return nx_timer_cli(argc, argv);
}
#endif
