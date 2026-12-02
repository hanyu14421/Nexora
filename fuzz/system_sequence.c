#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/fdholder.h"
#include "nexora/activation/socket.h"
#include "nexora/event/event.h"
#include "nexora/service/manager.h"
#include "nexora/service/state.h"
#include "nexora/timer/timer.h"
#include "../src/timer/timer-internal.h"
#include "system_fdholder.h"
#include "system_namespace.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NX_SYSTEM_FUZZ_MAX_INPUT 4096u
#define NX_SYSTEM_FUZZ_MAX_OPS 64u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_manager *manager;
    nx_activation *activation;
    unsigned fired;
    bool failed;
} system_event_context;

typedef struct {
    nx_timers *timers;
    nx_manager *manager;
    nx_timer_event event;
    uint64_t advance_us;
    bool fired;
    bool failed;
} system_timer_context;

typedef struct {
    unsigned hits;
} system_evtimer_context;

static uint64_t g_virtual_us;

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static uint64_t virtual_clock(clockid_t id)
{
    (void)id;
    return g_virtual_us;
}

static void fail(void)
{
    __builtin_trap();
}

static void cleanup_fixture(const char *root);

static bool write_unit(const char *root, const char *name, const char *body)
{
    char path[320];
    int fd;
    size_t len = strlen(body);
    ssize_t written;

    if (snprintf(path, sizeof(path), "%s/%s", root, name) >= (int)sizeof(path)) {
        return false;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    written = write(fd, body, len);
    (void)close(fd);
    if (written != (ssize_t)len) {
        (void)unlink(path);
        return false;
    }
    return true;
}

static void system_socket_event(nx_activation_packet *request, nx_error error,
                                void *user)
{
    system_event_context *ctx = user;

    if (ctx == NULL || ctx->manager == NULL || ctx->failed) {
        if (request != NULL) {
            nx_activation_packet_close(request);
        }
        return;
    }
    if (error != NX_OK || request == NULL) {
        ctx->failed = true;
        if (request != NULL) {
            nx_activation_packet_close(request);
        }
        return;
    }
    if (nx_manager_start_activation(ctx->manager, request) != NX_OK) {
        /* Ownership is consumed by the activation entry point on every path. */
        ctx->failed = true;
        return;
    }
    ctx->fired++;
    nx_activation_rearm(ctx->activation, "fuzz-system");
}

static int system_timer_dispatch(nx_event_source *source, void *user)
{
    system_timer_context *ctx = user;

    (void)source;
    g_virtual_us += ctx->advance_us;
    if (nx_timers_poll(ctx->timers, ctx->manager, 0, &ctx->event) != NX_OK ||
        !ctx->event.due) {
        ctx->failed = true;
        return NX_EVENT_CONTINUE;
    }
    ctx->fired = true;
    return NX_EVENT_CONTINUE;
}

static int system_evtimer_cb(nx_event_source *source, void *user)
{
    system_evtimer_context *ctx = user;

    (void)source;
    ctx->hits++;
    return NX_EVENT_CONTINUE;
}

static int connect_unix(const char *path)
{
    struct sockaddr_un address;
    int fd;

    if (strlen(path) >= sizeof(address.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, path);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool make_fixture(char root[256])
{
    char templ[] = "/tmp/nx-system-fuzz-XXXXXX";
    char *dir;
    static const char service[] =
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=/bin/sleep 30\n"
        "TimeoutStopSec=1\n"
        "Restart=no\n";

    dir = mkdtemp(templ);
    if (dir == NULL) {
        return false;
    }
    if (strlen(dir) >= 256u) {
        (void)rmdir(dir);
        return false;
    }
    strcpy(root, dir);
    if (!write_unit(root, "a.service", service)) {
        (void)rmdir(root);
        return false;
    }
    if (!write_unit(root, "b.service",
                    "[Unit]\nRequires=a.service\nAfter=a.service\n"
                    "[Service]\nType=simple\n"
                    "ExecStart=/bin/sleep 30\n"
                    "TimeoutStopSec=1\nRestart=no\n")) {
        cleanup_fixture(root);
        return false;
    }
    if (!write_unit(root, "fuzz-system.service", service) ||
        !write_unit(root, "fuzz-timer.service", service) ||
        !write_unit(root, "fuzz-timer.timer",
                    "[Timer]\nOnActiveSec=100ms\nAccuracySec=0\nUnit=fuzz-timer\n")) {
        cleanup_fixture(root);
        return false;
    }
    {
        char socket_body[768];
        if (snprintf(socket_body, sizeof(socket_body),
                     "[Socket]\nListenStream=%s/fuzz.sock\n"
                     "Service=fuzz-system\nAccept=no\n", root) >=
            (int)sizeof(socket_body) ||
            !write_unit(root, "fuzz-system.socket", socket_body)) {
            cleanup_fixture(root);
            return false;
        }
    }
    return true;
}

static void cleanup_fixture(const char *root)
{
    char path[320];

    if (snprintf(path, sizeof(path), "%s/a.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/b.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz-system.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz-system.socket", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz-timer.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz-timer.timer", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz.sock", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fd.sock", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    system_cleanup_namespace_unit(root);
    (void)rmdir(root);
}
static void check_query_is_pure(nx_manager *mgr)
{
    nx_service_state before_a = nx_manager_state(mgr, "a");
    nx_service_state before_b = nx_manager_state(mgr, "b");
    nx_service_state after_a = nx_manager_state(mgr, "a");
    nx_service_state after_b = nx_manager_state(mgr, "b");

    if (before_a != after_a || before_b != after_b) {
        fail();
    }
}

static size_t count_open_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    size_t count = 0;

    if (dir == NULL) {
        return 0;
    }
    {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_name[0] != '.') {
                count++;
            }
        }
    }
    (void)closedir(dir);
    return count;
}

static void check_requires(nx_manager *mgr)
{
    nx_service_state a = nx_manager_state(mgr, "a");
    nx_service_state b = nx_manager_state(mgr, "b");

    if (b == NX_SERVICE_RUNNING && a != NX_SERVICE_RUNNING) {
        fail();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char root[256];
    char socket_path[320];
    char fdholder_path[320];
    nx_manager mgr;
    nx_activation act;
    nx_timers timers;
    nx_fdholder holder;
    nx_event_loop *loop = NULL;
    nx_event_source *timer_source = NULL;
    nx_event_source *event_timer = NULL;
    system_timer_context timer_context;
    system_evtimer_context evtimer_context;
    system_event_context event_context;
    nx_unit_diag diag;
    bool manager_loaded = false;
    bool activation_ready = false;
    bool timers_ready = false;
    bool holder_open = false;
    bool socket_fired = false;
    bool timer_fired = false;
    bool fd_stored = false;
    bool signal_injected = false;
    size_t fd_base;
    size_t i;
    size_t ops;

    if (data == NULL || size > NX_SYSTEM_FUZZ_MAX_INPUT) {
        return 0;
    }
    fd_base = count_open_fds();
    g_virtual_us = 0;
    nx_timer_set_clock_hook(virtual_clock);
    if (!make_fixture(root)) {
        nx_timer_set_clock_hook(NULL);
        return 0;
    }

    nx_manager_init(&mgr);
    if (!system_write_namespace_unit(root)) {
        cleanup_fixture(root);
        nx_timer_set_clock_hook(NULL);
        return 0;
    }
    if (nx_manager_load_dir(&mgr, root, &diag) != NX_OK) {
        cleanup_fixture(root);
        nx_timer_set_clock_hook(NULL);
        return 0;
    }
    manager_loaded = true;

    nx_timers_init(&timers);
    nx_timers_set_state_dir(&timers, root);
    if (nx_timers_load_dir(&timers, root, &diag) != NX_OK ||
        nx_timers_start(&timers, &mgr) != NX_OK) {
        (void)nx_timers_stop_with_manager(&timers, &mgr);
        (void)nx_manager_shutdown(&mgr);
        cleanup_fixture(root);
        nx_timer_set_clock_hook(NULL);
        return 0;
    }
    timers_ready = true;

    if (snprintf(socket_path, sizeof(socket_path), "%s/fuzz.sock", root) >=
            (int)sizeof(socket_path) ||
        snprintf(fdholder_path, sizeof(fdholder_path), "%s/fd.sock", root) >=
            (int)sizeof(fdholder_path)) {
        fail();
    }
    nx_activation_init(&act);
    if (nx_activation_load_dir(&act, root, &diag) != NX_OK ||
        nx_activation_prepare(&act) != NX_OK) {
        (void)nx_activation_close(&act);
        (void)nx_timers_stop_with_manager(&timers, &mgr);
        (void)nx_manager_shutdown(&mgr);
        cleanup_fixture(root);
        nx_timer_set_clock_hook(NULL);
        return 0;
    }
    activation_ready = true;
    loop = nx_event_new();
    if (loop == NULL) {
        fail();
    }
    memset(&event_context, 0, sizeof(event_context));
    event_context.manager = &mgr;
    event_context.activation = &act;
    if (nx_activation_attach_event(&act, loop, system_socket_event,
                                   &event_context) != NX_OK) {
        fail();
    }

    nx_fdholder_init(&holder);
    if (nx_fdholder_open(&holder, fdholder_path) != NX_OK) {
        fail();
    }
    holder_open = true;

    memset(&timer_context, 0, sizeof(timer_context));
    timer_context.timers = &timers;
    timer_context.manager = &mgr;
    timer_source = nx_event_add_defer(loop, 0, system_timer_dispatch, &timer_context);
    if (timer_source == NULL) {
        fail();
    }
    memset(&evtimer_context, 0, sizeof(evtimer_context));

    ops = size < NX_SYSTEM_FUZZ_MAX_OPS ? size : NX_SYSTEM_FUZZ_MAX_OPS;
    for (i = 0; i < ops; i++) {
        unsigned op = data[i] % 14u;

        switch (op) {
        case 0:
            if (nx_manager_start(&mgr, "a") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_RUNNING) {
                    fail();
                }
            }
            break;
        case 1:
            if (nx_manager_stop(&mgr, "a") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_STOPPED ||
                    nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
                    fail();
                }
            }
            break;
        case 2:
            if (nx_manager_start(&mgr, "b") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_RUNNING ||
                    nx_manager_state(&mgr, "b") != NX_SERVICE_RUNNING) {
                    fail();
                }
            }
            break;
        case 3:
            if (nx_manager_stop(&mgr, "b") == NX_OK) {
                if (nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
                    fail();
                }
            }
            break;
        case 4:
            (void)nx_manager_poll(&mgr, 0);
            break;
        case 5:
            check_query_is_pure(&mgr);
            break;
        case 6:
            check_requires(&mgr);
            break;
        case 7:
            if (!socket_fired && !event_context.failed) {
                int client = connect_unix(socket_path);
                if (client >= 0) {
                    (void)close(client);
                    (void)nx_event_run(loop, 100);
                    if (event_context.failed ||
                        nx_manager_state(&mgr, "fuzz-system") !=
                            NX_SERVICE_RUNNING) {
                        fail();
                    }
                    socket_fired = event_context.fired == 1u;
                }
            }
            break;
        case 8:
            if (!timer_fired) {
                timer_context.advance_us = 150000u;
                if (nx_event_trigger(timer_source) != NX_OK ||
                    nx_event_run(loop, 0) <= 0) {
                    fail();
                }
                if (timer_context.failed || !timer_context.fired ||
                    nx_manager_state(&mgr, timer_context.event.service) !=
                        NX_SERVICE_RUNNING) {
                    fail();
                }
                timer_fired = true;
            }
            break;
        case 9:
            if (!fd_stored) {
                if (!system_holder_store(&holder, fdholder_path) ||
                    !system_holder_retrieve(&holder, fdholder_path) ||
                    !system_holder_list(&holder, fdholder_path) ||
                    !system_holder_getdump(&holder, fdholder_path) ||
                    !system_holder_delete(&holder, fdholder_path)) {
                    fail();
                }
                fd_stored = true;
            }
            break;
        case 10:
            if (!signal_injected) {
                nx_service *victim = nx_manager_find(&mgr, "a");
                if (victim != NULL && victim->has_proc && victim->proc.pid > 0) {
                    pid_t pid = victim->proc.pid;
                    (void)kill(pid, SIGTERM);
                    for (unsigned n = 0; n < 200u; n++) {
                        (void)nx_manager_poll(&mgr, 0);
                        if (!victim->has_proc) {
                            break;
                        }
                        (void)usleep(1000);
                    }
                    if (victim->has_proc || !victim->proc.reaped ||
                        nx_manager_state(&mgr, "a") != NX_SERVICE_FAILED) {
                        fail();
                    }
                    signal_injected = true;
                }
            }
            break;
        case 11:
            if (event_timer == NULL) {
                event_timer = nx_event_add_timer(loop, 1, 0, 0, system_evtimer_cb,
                                                 &evtimer_context);
                if (event_timer == NULL) {
                    fail();
                }
            } else if (nx_event_set_timer(event_timer, 1, 0) != NX_OK) {
                fail();
            }
            sleep_ms(2);
            if (nx_event_run(loop, 100) <= 0 || evtimer_context.hits == 0u) {
                fail();
            }
            break;
        case 13:
            if (!system_namespace_probe(&mgr, root)) {
                fail();
            }
            break;
        case 12:
            if (event_timer != NULL) {
                nx_event_source_free(event_timer);
                event_timer = NULL;
            }
            break;
        default:
            break;
        }
    }

    if (holder_open) {
        nx_fdholder_close(&holder);
        holder_open = false;
    }
    if (timers_ready) {
        if (nx_timers_stop_with_manager(&timers, &mgr) != NX_OK) {
            fail();
        }
        timers_ready = false;
    }
    if (activation_ready) {
        nx_activation_detach_event(&act);
        (void)nx_activation_close(&act);
        activation_ready = false;
    }
    if (event_timer != NULL) {
        nx_event_source_free(event_timer);
        event_timer = NULL;
    }
    if (timer_source != NULL) {
        nx_event_source_free(timer_source);
        timer_source = NULL;
    }
    if (loop != NULL) {
        nx_event_free(loop);
        loop = NULL;
    }
    if (manager_loaded) {
        if (nx_manager_shutdown(&mgr) != NX_OK) {
            fail();
        }
        manager_loaded = false;
    }
    for (i = 0; i < mgr.count; i++) {
        if (nx_lifecycle_state(&mgr.services[i].life) != NX_SERVICE_STOPPED ||
            mgr.services[i].has_proc || mgr.services[i].proc.active) {
            fail();
        }
    }
    if (nx_manager_job_count(&mgr) != 0) {
        fail();
    }
    if (access(socket_path, F_OK) == 0 || access(fdholder_path, F_OK) == 0) {
        fail();
    }
    if (count_open_fds() != fd_base) {
        fail();
    }
    cleanup_fixture(root);
    if (access(root, F_OK) == 0) {
        fail();
    }
    nx_timer_set_clock_hook(NULL);
    return 0;
}
