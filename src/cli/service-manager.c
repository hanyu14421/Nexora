#define _POSIX_C_SOURCE 200809L

#include "frontends.h"
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "nexora/service/dependency.h"
#include "nexora/service/manager.h"

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(const char *argv0)
{
    (void)fprintf(stderr,
                  "usage: %s <unit-dir> <command>\n"
                  "  list              list loaded units and states\n"
                  "  status <name>     show one unit\n"
                  "  plan <name>       print dependency levels without starting\n"
                  "  start <name>      start and supervise in the foreground\n"
                  "  run               start every unit and supervise until SIGINT\n",
                  argv0);
}

static void append_source(char *buf, size_t cap, const char *name)
{
    size_t used = strlen(buf);

    if (used != 0 && used + 1 < cap) {
        (void)snprintf(buf + used, cap - used, "|");
        used++;
    }
    if (used < cap) {
        (void)snprintf(buf + used, cap - used, "%s", name);
    }
}

static void print_service(const nx_service *svc)
{
    char reason[NX_LIFECYCLE_REASON_MAX];
    char sources[96] = "";

    (void)nx_lifecycle_reason(&svc->life, reason, sizeof(reason));
    if (svc->activation_sources & NX_ACTIVATION_EXPLICIT) {
        append_source(sources, sizeof(sources), "explicit");
    }
    if (svc->activation_sources & NX_ACTIVATION_SOCKET) {
        append_source(sources, sizeof(sources), "socket");
    }
    if (svc->activation_sources & NX_ACTIVATION_TIMER) {
        append_source(sources, sizeof(sources), "timer");
    }
    if (svc->activation_sources & NX_ACTIVATION_RESTART) {
        append_source(sources, sizeof(sources), "restart");
    }
    if (svc->transient_leases > 0) {
        append_source(sources, sizeof(sources), "instance-lease");
    }
    if (svc->owner != NULL && nx_manager_active_requires(svc->owner, svc->unit.name) > 0) {
        append_source(sources, sizeof(sources), "required");
    }
    if (sources[0] == '\0') {
        (void)snprintf(sources, sizeof(sources), "none");
    }
    (void)printf("%-16s %-8s kind=%-8s ready=%-9s target=%-8s phase=%-12s pid=%-7ld "
                 "restarts=%u last_exit=%d active=%s reason=%s\n",
                 svc->unit.name, nx_service_state_name(nx_lifecycle_state(&svc->life)),
                 nx_unit_kind_name(svc->unit.kind), nx_unit_ready_name(svc->unit.ready),
                 nx_service_target_name(nx_lifecycle_target(&svc->life)),
                 nx_service_phase_name(nx_service_phase_of(svc)),
                 svc->has_proc ? (long)svc->proc.pid : -1L, svc->restart_count,
                 svc->last_exit_code, sources, reason);
}

static int supervise(nx_manager *mgr)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    while (!g_stop) {
        (void)nx_manager_poll(mgr, 100);
    }
    (void)nx_manager_shutdown(mgr);
    return 0;
}

int nx_service_cli(int argc, char **argv)
{
    nx_manager mgr;
    nx_unit_diag diag;
    const char *dir;
    const char *cmd;
    nx_error err;

    if (argc < 3) {
        usage(argv[0]);
        return 2;
    }
    dir = argv[1];
    cmd = argv[2];
    nx_manager_init(&mgr);
    err = nx_manager_load_dir(&mgr, dir, &diag);
    if (err != NX_OK) {
        (void)fprintf(stderr, "load failed: %s (line %d)\n", nx_unit_diag_message(&diag),
                      diag.line);
        return 1;
    }
    if (strcmp(cmd, "list") == 0) {
        for (size_t i = 0; i < nx_manager_count(&mgr); i++) {
            print_service(&mgr.services[i]);
        }
        return 0;
    }
    if (strcmp(cmd, "status") == 0 || strcmp(cmd, "plan") == 0 || strcmp(cmd, "start") == 0) {
        const nx_service *svc;
        if (argc < 4) {
            usage(argv[0]);
            return 2;
        }
        if (strcmp(cmd, "status") == 0) {
            svc = nx_manager_find_const(&mgr, argv[3]);
            if (svc == NULL) {
                (void)fprintf(stderr, "unknown unit '%s'\n", argv[3]);
                return 1;
            }
            print_service(svc);
            return 0;
        }
        if (strcmp(cmd, "plan") == 0) {
            nx_unit units[NX_UNIT_MAX];
            nx_start_plan plan;
            for (size_t i = 0; i < mgr.count; i++) {
                units[i] = mgr.services[i].unit;
            }
            err = nx_dependency_plan(units, mgr.count, argv[3], &plan, &diag);
            if (err != NX_OK) {
                (void)fprintf(stderr, "plan failed: %s\n", nx_unit_diag_message(&diag));
                return 1;
            }
            for (size_t i = 0; i < plan.count; i++) {
                (void)printf("level %zu: %s\n", plan.entries[i].level,
                             units[plan.entries[i].index].name);
            }
            return 0;
        }
        err = nx_manager_start(&mgr, argv[3]);
        if (err != NX_OK) {
            (void)fprintf(stderr, "start failed: %s (%s)\n", nx_error_name(err),
                          nx_manager_error_message(&mgr));
            (void)nx_manager_shutdown(&mgr);
            return 1;
        }
        return supervise(&mgr);
    }
    if (strcmp(cmd, "reload") == 0) {
        /* This CLI has no control channel to a live Manager. Do not pretend
         * that a freshly loaded, STOPPED unit can be reloaded. */
        (void)fprintf(stderr,
                      "reload unavailable: no running Manager control channel; "
                      "use nx_manager_reload() in-process\n");
        return 2;
    }
    if (strcmp(cmd, "run") == 0) {
        err = nx_manager_start_all(&mgr);
        if (err != NX_OK) {
            (void)fprintf(stderr, "some units failed to start: %s\n",
                          nx_manager_error_message(&mgr));
            (void)nx_manager_shutdown(&mgr);
            return 1;
        }
        return supervise(&mgr);
    }
    usage(argv[0]);
    return 2;
}

#ifdef NX_FRONTEND_STANDALONE
int main(int argc, char **argv)
{
    return nx_service_cli(argc, argv);
}
#endif
