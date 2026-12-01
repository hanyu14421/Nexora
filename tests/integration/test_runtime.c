#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

typedef struct {
    int fd;
    char buf[16384];
    size_t len;
} conn;

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int connect_control(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static int read_line(nx_runtime *runtime, conn *c, char *out, size_t cap, unsigned timeout_ms)
{
    unsigned waited = 0;

    while (waited <= timeout_ms) {
        size_t i;

        for (i = 0; i < c->len; i++) {
            if (c->buf[i] == '\n') {
                size_t len = i;
                if (len > 0 && c->buf[len - 1] == '\r') {
                    len--;
                }
                if (len >= cap) {
                    len = cap - 1;
                }
                memcpy(out, c->buf, len);
                out[len] = '\0';
                memmove(c->buf, c->buf + i + 1, c->len - i - 1);
                c->len -= i + 1;
                return 1;
            }
        }
        {
            ssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - c->len, MSG_DONTWAIT);
            if (n > 0) {
                c->len += (size_t)n;
                continue;
            }
            if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                return 0;
            }
        }
        (void)nx_runtime_poll(runtime, 0);
        sleep_ms(1);
        waited++;
    }
    return 0;
}

static int send_line(conn *c, const char *line)
{
    char buf[600];
    size_t len = strlen(line);
    ssize_t n;

    if (len >= sizeof(buf) - 2) {
        return 0;
    }
    (void)snprintf(buf, sizeof(buf), "%s\n", line);
    n = send(c->fd, buf, strlen(buf), 0);
    return n == (ssize_t)strlen(buf);
}

static int command(nx_runtime *runtime, conn *c, const char *line, char *out, size_t cap,
                   int *saw_event)
{
    char tmp[1024];
    unsigned i;

    if (saw_event != NULL) {
        *saw_event = 0;
    }
    if (!send_line(c, line)) {
        return 0;
    }
    for (i = 0; i < 3000; i++) {
        if (!read_line(runtime, c, tmp, sizeof(tmp), 20)) {
            continue;
        }
        if (strncmp(tmp, "EVENT ", 6) == 0) {
            if (saw_event != NULL) {
                *saw_event = 1;
            }
            continue;
        }
        (void)snprintf(out, cap, "%s", tmp);
        return 1;
    }
    return 0;
}

static int wait_status(nx_runtime *runtime, conn *c, const char *unit, const char *want)
{
    unsigned i;

    for (i = 0; i < 2000; i++) {
        char status[1024];
        char req[128];
        char state[64];

        (void)snprintf(req, sizeof(req), "status %s", unit);
        if (!command(runtime, c, req, status, sizeof(status), NULL)) {
            return 0;
        }
        (void)snprintf(state, sizeof(state), "state=%s", want);
        if (strstr(status, state) != NULL && strstr(status, "busy=0") != NULL) {
            return 1;
        }
        (void)nx_runtime_poll(runtime, 0);
        sleep_ms(1);
    }
    return 0;
}

static int write_service(const char *root)
{
    return nx_tmp_write(root, "app.service",
                        "[Unit]\nDescription=app\n[Service]\nType=simple\n"
                        "ExecStart=/bin/sleep 30\nTimeoutStopSec=2\nRestart=no\n");
}

static void nx_test_ipc_restart_and_event_stream(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    conn c;
    char line[1024];
    int saw_event = 0;
    int ok;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "runtime")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_service(root));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);

    memset(&c, 0, sizeof(c));
    c.fd = connect_control(control);
    NX_CHECK(c.fd >= 0);
    if (c.fd < 0) {
        nx_runtime_stop(&runtime);
        nx_runtime_close(&runtime);
        return;
    }
    NX_CHECK(read_line(&runtime, &c, line, sizeof(line), 500));
    NX_CHECK(strstr(line, "welcome") != NULL);

    ok = command(&runtime, &c, "hello", line, sizeof(line), NULL);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK hello") != NULL);
    NX_CHECK(strstr(line, "proto=1") != NULL);

    ok = command(&runtime, &c, "list", line, sizeof(line), NULL);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK list") != NULL);
    NX_CHECK(strstr(line, "services=1") != NULL);
    NX_CHECK(read_line(&runtime, &c, line, sizeof(line), 100));
    NX_CHECK(strstr(line, "SVC name=app") != NULL);
    NX_CHECK(read_line(&runtime, &c, line, sizeof(line), 100));
    NX_CHECK(strstr(line, "END") != NULL);

    ok = command(&runtime, &c, "start app", line, sizeof(line), NULL);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK start") != NULL);
    NX_CHECK(wait_status(&runtime, &c, "app", "running"));

    ok = command(&runtime, &c, "status app", line, sizeof(line), NULL);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "kind=service") != NULL);
    NX_CHECK(strstr(line, "pid=") != NULL);

    ok = command(&runtime, &c, "subscribe", line, sizeof(line), NULL);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK subscribe") != NULL);

    ok = command(&runtime, &c, "restart app", line, sizeof(line), &saw_event);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK restart") != NULL);
    {
        unsigned i;
        char ev[1024];
        for (i = 0; i < 20 && !saw_event; i++) {
            if (read_line(&runtime, &c, ev, sizeof(ev), 50) &&
                strncmp(ev, "EVENT ", 6) == 0) {
                NX_CHECK(strstr(ev, "unit=app") != NULL || strstr(ev, "module=") != NULL);
                NX_CHECK(strstr(ev, " req=") != NULL);
                saw_event = 1;
            }
        }
    }
    NX_CHECK(saw_event);
    NX_CHECK(wait_status(&runtime, &c, "app", "running"));

    ok = command(&runtime, &c, "stop app", line, sizeof(line), &saw_event);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK stop") != NULL);
    NX_CHECK(wait_status(&runtime, &c, "app", "stopped"));

    ok = command(&runtime, &c, "quit", line, sizeof(line), NULL);
    NX_CHECK(ok);
    NX_CHECK(strstr(line, "OK quit") != NULL);
    (void)close(c.fd);

    /* A subscriber that disconnects without reading must not disturb the
     * runtime loop or the next client. */
    sleep_ms(50);
    (void)nx_runtime_poll(&runtime, 0);
    NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);
    (void)nx_runtime_poll(&runtime, 0);
    {
        conn c2;
        memset(&c2, 0, sizeof(c2));
        c2.fd = connect_control(control);
        NX_CHECK(c2.fd >= 0);
        if (c2.fd >= 0) {
            NX_CHECK(read_line(&runtime, &c2, line, sizeof(line), 500));
            NX_CHECK(strstr(line, "welcome") != NULL);
            ok = command(&runtime, &c2, "status app", line, sizeof(line), NULL);
            NX_CHECK(ok);
            NX_CHECK(strstr(line, "OK status") != NULL);
            NX_CHECK_INT(nx_runtime_request_shutdown(&runtime, "sleep"),
                         NX_ERR_INVALID_ARGUMENT);
            ok = command(&runtime, &c2, "shutdown reboot", line, sizeof(line), NULL);
            NX_CHECK(ok);
            NX_CHECK(strstr(line, "OK shutdown") != NULL);
            NX_CHECK(strstr(line, "action=reboot") != NULL);
            NX_CHECK(runtime.shutdown_requested);
            NX_CHECK_STR(runtime.shutdown_action, "reboot");
            NX_CHECK_INT(nx_runtime_request_shutdown(&runtime, "halt"),
                         NX_ERR_CONFLICT);
            (void)close(c2.fd);
        }
    }
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}


static int write_socket_units(const char *root)
{
    char socket_body[768];

    if (!nx_tmp_write(root, "app.service",
                      "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                      "TimeoutStopSec=2\n")) {
        return 0;
    }
    (void)snprintf(socket_body, sizeof(socket_body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n", root);
    return nx_tmp_write(root, "app.socket", socket_body);
}

static void wait_running(nx_runtime *runtime, const char *name, unsigned timeout_ms)
{
    unsigned waited = 0;

    while (waited <= timeout_ms &&
           nx_manager_state(&runtime->manager, name) != NX_SERVICE_RUNNING) {
        (void)nx_runtime_poll(runtime, 0);
        sleep_ms(5);
        waited += 5;
    }
}

static void nx_test_socket_activation_keeps_listener(void)
{
    char root[256];
    char state[320];
    char control[384];
    char sock_path[384];
    char line[1024];
    nx_runtime runtime;
    conn c;
    int trigger_fd;
    int second_fd;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-sock")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(sock_path, sizeof(sock_path), "%s/app.sock", root);
    NX_CHECK(write_socket_units(root));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);

    trigger_fd = connect_control(sock_path);
    NX_REQUIRE(trigger_fd >= 0);
    wait_running(&runtime, "app", 2000);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_RUNNING);
    (void)nx_runtime_poll(&runtime, 0);
    NX_CHECK(runtime.socket_activations >= 1);

    second_fd = connect_control(sock_path);
    NX_REQUIRE(second_fd >= 0);
    (void)nx_runtime_poll(&runtime, 0);
    /* While the service owns the listener, a queued connection must not be
     * reported as a fresh activation. Keeping it disarmed avoids both a
     * duplicate-suppression busy loop and TriggerLimit burn. */
    NX_CHECK_INT(runtime.duplicate_suppressed, 0);
    {
        const nx_socket_runtime *rt = nx_activation_find(&runtime.activation, "app");

        NX_REQUIRE(rt != NULL);
        NX_CHECK(rt->fd >= 0);
        NX_CHECK_INT(rt->state, NX_SOCKET_STATE_LISTENING);
    }
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_service_count(&runtime), 1);

    memset(&c, 0, sizeof(c));
    c.fd = connect_control(control);
    NX_CHECK(c.fd >= 0);
    if (c.fd >= 0) {
        NX_CHECK(read_line(&runtime, &c, line, sizeof(line), 500));
        NX_CHECK(strstr(line, "welcome") != NULL);
        NX_CHECK(command(&runtime, &c, "status app", line, sizeof(line), NULL));
        NX_CHECK(strstr(line, "state=running") != NULL);
        (void)close(c.fd);
    }
    if (second_fd >= 0) {
        (void)close(second_fd);
    }
    if (trigger_fd >= 0) {
        (void)close(trigger_fd);
    }
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static int write_timer_units(const char *root)
{
    if (!nx_tmp_write(root, "app.service",
                      "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                      "TimeoutStopSec=2\n")) {
        return 0;
    }
    return nx_tmp_write(root, "app.timer",
                        "[Timer]\nOnActiveSec=500ms\nAccuracySec=0\nUnit=app.service\n");
}

static void nx_test_timer_does_not_duplicate_running_service(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    unsigned waited = 0;
    int pid_before;
    int pid_after;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-timer")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_timer_units(root));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_manager_start(&runtime.manager, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_RUNNING);
    pid_before = (int)runtime.manager.services[0].proc.pid;

    /* A second load must not memset the live runtime or orphan its child. */
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_ERR_CONFLICT);
    NX_CHECK_INT((int)runtime.manager.services[0].proc.pid, pid_before);
    NX_CHECK(nx_manager_owns_pid(&runtime.manager, (pid_t)pid_before));

    while (runtime.timer_fires == 0 && waited < 2500) {
        (void)nx_runtime_poll(&runtime, 0);
        sleep_ms(10);
        waited += 10;
    }
    NX_CHECK(runtime.timer_fires >= 1);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_RUNNING);
    pid_after = (int)runtime.manager.services[0].proc.pid;
    NX_CHECK_INT(pid_after, pid_before);
    NX_CHECK_INT(runtime.duplicate_suppressed, 0);
    /* close() itself must stop the runtime before releasing manager resources. */
    nx_runtime_close(&runtime);
    NX_CHECK(!runtime.loaded);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_STOPPED);
}


static void nx_test_template_socket_links_to_base_service(void)
{
    char root[256];
    char state[320];
    char control[384];
    char body[768];
    nx_runtime runtime;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-template")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(nx_tmp_write(root, "tmpl@.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"));
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/tmpl.sock\nAccept=yes\nService=tmpl@\n", root);
    NX_CHECK(nx_tmp_write(root, "conn.socket", body));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_service_requires_prepared_socket(void)
{
    char root[256];
    char state[320];
    char control[384];
    char body[768];
    nx_runtime runtime;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-dep")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(nx_tmp_write(root, "dep.service",
                          "[Service]\nExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/dep.sock\nService=dep\n", root);
    NX_CHECK(nx_tmp_write(root, "dep.socket", body));
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Unit]\nRequires=dep.socket\n[Service]\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));

    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_manager_start(&runtime.manager, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "dep.socket"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_service_count(&runtime), 2);

    NX_CHECK_INT(nx_manager_stop(&runtime.manager, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "dep.socket"), NX_SERVICE_STOPPED);
    nx_runtime_stop(&runtime);
    nx_runtime_close(&runtime);
}

static void nx_test_service_requires_prepared_timer(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-deptimer")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(nx_tmp_write(root, "tick.service",
                          "[Service]\nExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "base.service",
                          "[Service]\nExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "tick.timer",
                          "[Unit]\nRequires=base.service\nAfter=base.service\n"
                          "[Timer]\nOnBootSec=3600\nUnit=tick\n"));
    NX_CHECK(nx_tmp_write(root, "waiter.service",
                          "[Unit]\nRequires=tick.timer\n[Service]\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=2\n"));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_manager_start(&runtime.manager, "waiter"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "base"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "tick.timer"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "waiter"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_service_count(&runtime), 3);
    NX_CHECK_INT(nx_manager_stop(&runtime.manager, "waiter"), NX_OK);
    for (int poll = 0; poll < 20; poll++) {
        if (nx_manager_state(&runtime.manager, "base") == NX_SERVICE_STOPPED) {
            break;
        }
        (void)nx_manager_poll(&runtime.manager, 10);
    }
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "tick.timer"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "base"), NX_SERVICE_STOPPED);
    nx_runtime_stop(&runtime);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_ipc_restart_and_event_stream);
    NX_RUN(nx_test_socket_activation_keeps_listener);
    NX_RUN(nx_test_timer_does_not_duplicate_running_service);
    NX_RUN(nx_test_template_socket_links_to_base_service);
    NX_RUN(nx_test_service_requires_prepared_socket);
    NX_RUN(nx_test_service_requires_prepared_timer);
    NX_TEST_END();
}
