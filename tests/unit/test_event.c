#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "nexora/service/event.h"
#include "nexora/service/manager.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static nx_event make_event(const char *unit, const char *message)
{
    nx_event event;

    memset(&event, 0, sizeof(event));
    event.type = NX_EVENT_STATE;
    event.old_state = NX_SERVICE_STARTING;
    event.new_state = NX_SERVICE_RUNNING;
    event.phase = NX_PHASE_ACTIVE;
    event.result = NX_OK;
    (void)snprintf(event.unit, sizeof(event.unit), "%s", unit);
    (void)snprintf(event.message, sizeof(event.message), "%s", message);
    return event;
}

static void nx_test_ring_bounded_and_drops_oldest(void)
{
    nx_event_bus bus;
    nx_event event;
    size_t i;

    nx_event_bus_init(&bus);
    for (i = 0; i < NX_EVENT_QUEUE_MAX + 2; i++) {
        nx_event ev = make_event("web", "state change");
        NX_CHECK(nx_event_bus_publish(&bus, ev));
    }
    NX_CHECK_INT(nx_event_bus_dropped(&bus), 2);
    NX_CHECK_INT(nx_event_bus_latest(&bus), NX_EVENT_QUEUE_MAX + 2);
    NX_CHECK_INT(nx_event_bus_oldest(&bus), 3);
    NX_CHECK(nx_event_bus_find(&bus, 3, &event));
    NX_CHECK_INT(event.seq, 3);
    NX_CHECK(nx_event_bus_peek(&bus, &event));
    NX_CHECK_INT(event.seq, 3);
    NX_CHECK(nx_event_bus_pop(&bus, &event));
    NX_CHECK_INT(event.seq, 3);
    NX_CHECK_INT(nx_event_bus_oldest(&bus), 4);
    NX_CHECK(nx_event_bus_find(&bus, 2, &event) == false);
}

static void nx_test_log_is_structured_and_filtered(void)
{
    char path[128];
    nx_log_sink log;
    nx_event event;

    (void)snprintf(path, sizeof(path), "/tmp/nx-log-%ld.txt", (long)getpid());
    (void)unlink(path);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, "web"), NX_OK);
    event = make_event("web", "hello \"world\"\nnext");
    NX_CHECK(nx_log_event(&log, &event));
    event = make_event("db", "filtered out");
    NX_CHECK(nx_log_event(&log, &event));
    NX_CHECK_INT(log.written, 1);
    nx_log_close(&log);
    {
        FILE *f = fopen(path, "r");
        char line[1024];
        NX_CHECK(f != NULL);
        if (f != NULL) {
            NX_CHECK(fgets(line, sizeof(line), f) != NULL);
            NX_CHECK(strstr(line, "\"type\":\"state\"") != NULL);
            NX_CHECK(strstr(line, "\"unit\":\"web\"") != NULL);
            NX_CHECK(strstr(line, "\"phase\":\"active\"") != NULL);
            /* JSON escaping keeps the message on one physical line. */
            NX_CHECK(strstr(line, "\"msg\":\"hello \\\"world\\\"\\nnext\"") != NULL);
            NX_CHECK(fgets(line, sizeof(line), f) == NULL);
            (void)fclose(f);
        }
    }
    (void)unlink(path);
}

static void nx_test_cleanup_phase(void)
{
    nx_service svc;

    memset(&svc, 0, sizeof(svc));
    nx_lifecycle_init(&svc.life, NX_SERVICE_STOPPING, 10, "cleanup");
    svc.proc.reaped = true;
    svc.proc.containment = (struct nx_proc_containment *)(void *)1;
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_CLEANUP);
    NX_CHECK_STR(nx_service_phase_name(NX_PHASE_CLEANUP), "cleanup");
    svc.proc.containment = NULL;
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_DEACTIVATING);
}

static void nx_test_full_log_pipe_drops_without_blocking(void)
{
    int fds[2];
    nx_log_sink log;
    nx_event event;
    char fill[4096];
    int flags;
    size_t i;

    NX_REQUIRE(pipe(fds) == 0);
    flags = fcntl(fds[1], F_GETFL);
    NX_REQUIRE(flags >= 0);
    NX_CHECK(fcntl(fds[1], F_SETFL, flags | O_NONBLOCK) == 0);
    memset(fill, 'x', sizeof(fill));
    for (i = 0; i < 64; i++) {
        ssize_t n = write(fds[1], fill, sizeof(fill));
        if (n < 0) {
            break;
        }
    }
    nx_log_init(&log);
    log.fd = fds[1];
    log.owns_fd = false;
    log.min_level = NX_LOG_INFO;
    event = make_event("web", "pressure");
    NX_CHECK(!nx_log_event(&log, &event));
    NX_CHECK_INT(log.written, 0);
    NX_CHECK_INT(log.dropped, 1);
    (void)close(fds[0]);
    (void)close(fds[1]);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_ring_bounded_and_drops_oldest);
    NX_RUN(nx_test_log_is_structured_and_filtered);
    NX_RUN(nx_test_cleanup_phase);
    NX_RUN(nx_test_full_log_pipe_drops_without_blocking);
    NX_TEST_END();
}
