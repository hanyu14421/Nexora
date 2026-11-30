#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nexora/log/log.h"
#include "nexora/runtime/runtime.h"
#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"

static bool file_contains(const char *path, const char *needle)
{
    char buf[8192];
    FILE *f = fopen(path, "r");
    size_t n;

    if (f == NULL) {
        return false;
    }
    n = fread(buf, 1, sizeof(buf) - 1, f);
    (void)fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static bool file_contains_full(const char *path, const char *needle)
{
    char buf[65536];
    FILE *f = fopen(path, "r");
    bool found = false;

    if (f == NULL) {
        return false;
    }
    while (fgets(buf, sizeof(buf), f) != NULL) {
        if (strstr(buf, needle) != NULL) {
            found = true;
            break;
        }
    }
    (void)fclose(f);
    return found;
}

static size_t count_occurrences_full(const char *path, const char *needle)
{
    char buf[65536];
    FILE *f = fopen(path, "r");
    size_t count = 0;

    if (f == NULL) {
        return 0;
    }
    while (fgets(buf, sizeof(buf), f) != NULL) {
        const char *p = buf;
        while ((p = strstr(p, needle)) != NULL) {
            count++;
            p += strlen(needle);
        }
    }
    (void)fclose(f);
    return count;
}

static bool wait_log(nx_manager *mgr, const char *path, const char *needle)
{
    size_t i;

    for (i = 0; i < 400; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (file_contains(path, needle)) {
            return true;
        }
        {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return file_contains(path, needle);
}

static bool wait_state(nx_manager *mgr, const char *name, nx_service_state want)
{
    size_t i;

    for (i = 0; i < 400; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_manager_state(mgr, name) == want) {
            return true;
        }
        {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return nx_manager_state(mgr, name) == want;
}

static nx_error open_sink_for_tmp(nx_log_sink *log, const char *root)
{
    char path[320];

    (void)snprintf(path, sizeof(path), "%s/manager.log", root);
    return nx_log_open(log, path, NX_LOG_INFO, NULL);
}

/* Both descriptors become named records, partial writes are reassembled by
 * line, and a final unterminated line is flushed when the pipe reaches EOF. */
static void nx_test_service_stdout_stderr(void)
{
    char root[256];
    char log_path[320];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_log_sink log;

    if (!nx_tmp_make(root, sizeof(root), "output-stdio")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'echo out-one; printf out-; sleep 0.1; "
                          "echo two; echo err-one >&2; echo final-partial'\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);

    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"out-one\""));
    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"out-two\""));
    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"err-one\""));
    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"final-partial\""));
    NX_CHECK(file_contains(log_path, "\"type\":\"service-output\""));
    NX_CHECK(file_contains(log_path, "\"module\":\"service\""));
    NX_CHECK(file_contains(log_path, "\"unit\":\"app\""));
    NX_CHECK(file_contains(log_path, "\"stream\":\"stdout\""));
    NX_CHECK(file_contains(log_path, "\"stream\":\"stderr\""));

    NX_CHECK(wait_state(&mgr, "app", NX_SERVICE_STOPPED));
    nx_log_close(&log);
}

/* A line that cannot fit in one record is dropped whole; the next short line
 * must still be framed and delivered, proving the oversized line does not
 * poison the reader state. */
static void nx_test_overlong_line_does_not_poison_stream(void)
{
    char root[256];
    char log_path[320];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_log_sink log;

    if (!nx_tmp_make(root, sizeof(root), "output-long")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'i=0; while [ $i -lt 2000 ]; do printf x; "
                          "i=$((i+1)); done; echo; echo after-long'\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);

    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"after-long\""));
    NX_CHECK(!file_contains(log_path, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"));
    NX_CHECK(wait_state(&mgr, "app", NX_SERVICE_STOPPED));
    nx_log_close(&log);
}

static nx_error start_handler_packet(nx_manager *mgr, const char *log_dir, int *peer)
{
    nx_activation_packet pkt;
    int sv[2];

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return NX_ERR_IO;
    }
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 2;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "handler@");
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "conn");
    (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%s", log_dir);
    *peer = sv[1];
    return nx_manager_start_activation(mgr, &pkt);
}

/* Accept=yes handlers use the same sink and keep their historical plain-text
 * instance log as a mirror. */
static void nx_test_instance_output_to_sink_and_raw_file(void)
{
    char root[256];
    char logs[300];
    char log_path[320];
    char raw[384];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_log_sink log;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "output-instance")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    NX_CHECK_INT(mkdir(logs, 0755), 0);
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    (void)snprintf(raw, sizeof(raw), "%s/handler@1.service.log", logs);
    NX_CHECK(nx_tmp_write(root, "handler@.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'echo hand-out; sleep 1'\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);

    NX_CHECK_INT(start_handler_packet(&mgr, logs, &peer), NX_OK);
    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"hand-out\""));
    NX_CHECK(file_contains(log_path, "\"module\":\"instance\""));
    NX_CHECK(file_contains(log_path, "\"unit\":\"handler@1.service\""));
    NX_CHECK(file_contains(raw, "hand-out"));

    {
        size_t i;
        for (i = 0; i < 400 && nx_manager_instance_count(&mgr) > 0; i++) {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nx_manager_poll(&mgr, 0);
            (void)nanosleep(&ts, NULL);
        }
        NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_manager_close_outputs(&mgr);
    nx_log_close(&log);
    close(peer);
}

/* An exiting handler can leave hundreds of KiB queued in both pipes. Closing
 * the read ends after one fixed 64 KiB drain loses the tail; every record up
 * to the final marker must reach the sink. */
static void nx_test_instance_exit_drains_queued_tail(void)
{
    char root[256];
    char logs[300];
    char log_path[320];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_log_sink log;
    int peer = -1;

    if (!nx_tmp_make(root, sizeof(root), "output-tail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    NX_CHECK_INT(mkdir(logs, 0755), 0);
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    NX_CHECK(nx_tmp_write(root, "handler@.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=awk 'BEGIN{line=\"\"; for(i=0;i<380;i++) "
                          "line=line \"o\"; for(i=0;i<600;i++) print line \" out-\" i; "
                          "for(i=0;i<600;i++) print line \" err-\" i > \"/dev/stderr\"; exit}'\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);
    NX_CHECK_INT(start_handler_packet(&mgr, logs, &peer), NX_OK);

    /* Let both pipes fill and the handler exit before the first poll. */
    {
        struct timespec ts = {0, 120 * 1000 * 1000};
        (void)nanosleep(&ts, NULL);
    }
    {
        size_t i;
        for (i = 0; i < 600 && nx_manager_instance_count(&mgr) > 0; i++) {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nx_manager_poll(&mgr, 0);
            (void)nanosleep(&ts, NULL);
        }
    }
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    NX_CHECK(file_contains_full(log_path, "\"msg\":\""));
    NX_CHECK(file_contains_full(log_path, "out-599"));
    NX_CHECK(file_contains_full(log_path, "err-599"));
    NX_CHECK_INT(count_occurrences_full(log_path, " out-"), 600);
    NX_CHECK_INT(count_occurrences_full(log_path, " err-"), 600);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_manager_close_outputs(&mgr);
    nx_log_close(&log);
    close(peer);
}

/* An output writer outside the supervised process group can keep the pipe's
 * write end alive after the handler exits. The manager must not block its poll
 * loop on the old 2-second flush; it keeps the instance slot and read ends
 * across polls until EOF and captures the late tail. The writer is a duplicate
 * of the child's stdout held by the test process, so cgroup containment cannot
 * kill it and the scenario is deterministic on every CI host. */
static void nx_test_instance_external_writer_closes_across_polls(void)
{
    char root[256];
    char logs[300];
    char log_path[320];
    char proc_fd[128];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_log_sink log;
    nx_instance *inst;
    int peer = -1;
    int wfd = -1;
    long max_poll_us = 0;

    if (!nx_tmp_make(root, sizeof(root), "output-escaped")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    NX_CHECK_INT(mkdir(logs, 0755), 0);
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    NX_CHECK(nx_tmp_write(root, "handler@.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'echo leader-done; sleep 5'\n"
                          "TimeoutStopSec=2\n"));
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);
    NX_CHECK_INT(start_handler_packet(&mgr, logs, &peer), NX_OK);
    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"leader-done\""));

    inst = &mgr.instances[0];
    NX_CHECK(inst->active && inst->proc.pid > 0);
    (void)snprintf(proc_fd, sizeof(proc_fd), "/proc/%d/fd/1", (int)inst->proc.pid);
    wfd = open(proc_fd, O_WRONLY | O_CLOEXEC);
    NX_REQUIRE(wfd >= 0);
    if (wfd < 0) {
        close(peer);
        return;
    }

    /* TERM lets the leader exit; the test's duplicated write end remains. */
    NX_CHECK_INT(kill(inst->proc.pid, SIGTERM), 0);
    NX_CHECK_INT(write(wfd, "escaped-tail\n", 13), 13);

    {
        size_t i;
        for (i = 0; i < 300 && !file_contains(log_path, "escaped-tail"); i++) {
            struct timespec before;
            struct timespec after;
            long us;
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)clock_gettime(CLOCK_MONOTONIC, &before);
            (void)nx_manager_poll(&mgr, 0);
            (void)clock_gettime(CLOCK_MONOTONIC, &after);
            us = (after.tv_sec - before.tv_sec) * 1000000L +
                 (after.tv_nsec - before.tv_nsec) / 1000L;
            if (us > max_poll_us) {
                max_poll_us = us;
            }
            (void)nanosleep(&ts, NULL);
        }
    }
    NX_CHECK(file_contains(log_path, "escaped-tail"));
    NX_CHECK(max_poll_us < 600000L);
    (void)close(wfd);
    wfd = -1;
    {
        size_t i;
        for (i = 0; i < 300 && nx_manager_instance_count(&mgr) > 0; i++) {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nx_manager_poll(&mgr, 0);
            (void)nanosleep(&ts, NULL);
        }
    }
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    NX_CHECK(!file_contains(log_path, "service-output-abandoned"));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_manager_close_outputs(&mgr);
    nx_log_close(&log);
    close(peer);
}

/* Real setsid descendant: without containment it escapes the process group
 * and keeps the pipe write end; with cooperative cgroup containment it stays
 * in the cgroup and is killed before it can write. Both paths must keep the
 * runtime poll bounded and close the instance without a lost-tail ambiguity. */
static void nx_test_instance_setsid_descendant_bounded(void)
{
    char root[256];
    char logs[300];
    char log_path[320];
    char body[1024];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_log_sink log;
    nx_instance *inst;
    int peer = -1;
    long max_poll_us = 0;
    bool contained;

    if (!nx_tmp_make(root, sizeof(root), "output-setsid")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    NX_CHECK_INT(mkdir(logs, 0755), 0);
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    /* The leader waits for a marker written by the detached child, so the
     * manager cannot observe the old process group as non-empty and SIGKILL
     * the child before setsid() has run. */
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'setsid sh -c \"echo ready > %s/detached; "
                   "sleep 1; echo setsid-tail\" & while [ ! -f %s/detached ]; do "
                   "sleep 0.01; done; echo leader-done'\n"
                   "TimeoutStopSec=2\n", root, root);
    NX_CHECK(nx_tmp_write(root, "handler@.service", body));
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);
    NX_CHECK_INT(start_handler_packet(&mgr, logs, &peer), NX_OK);
    NX_CHECK(wait_log(&mgr, log_path, "\"msg\":\"leader-done\""));
    inst = &mgr.instances[0];
    contained = inst->proc.containment != NULL;

    {
        size_t i;
        for (i = 0; i < 400 && nx_manager_instance_count(&mgr) > 0; i++) {
            struct timespec before;
            struct timespec after;
            long us;
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)clock_gettime(CLOCK_MONOTONIC, &before);
            (void)nx_manager_poll(&mgr, 0);
            (void)clock_gettime(CLOCK_MONOTONIC, &after);
            us = (after.tv_sec - before.tv_sec) * 1000000L +
                 (after.tv_nsec - before.tv_nsec) / 1000L;
            if (us > max_poll_us) {
                max_poll_us = us;
            }
            (void)nanosleep(&ts, NULL);
        }
    }
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    NX_CHECK(max_poll_us < 600000L);
    if (contained) {
        NX_CHECK(!file_contains(log_path, "\"msg\":\"setsid-tail\""));
    } else {
        NX_CHECK(file_contains(log_path, "\"msg\":\"setsid-tail\""));
        NX_CHECK(!file_contains(log_path, "service-output-abandoned"));
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_manager_close_outputs(&mgr);
    nx_log_close(&log);
    close(peer);
}

/* One stream reaches EOF while the other still has a silent live writer.
 * The bounded close path must observe EOF on the first stream without
 * treating it as progress for the EAGAIN stream, or it spins until the
 * process exits. */
static void nx_test_flush_single_stream_eof_is_bounded(void)
{
    char root[256];
    char log_path[320];
    nx_manager mgr;
    nx_log_sink log;
    nx_service_output out;
    int outpipe[2] = {-1, -1};
    int errpipe[2] = {-1, -1};
    struct timespec before;
    struct timespec after;

    if (!nx_tmp_make(root, sizeof(root), "output-eof-flush")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    nx_manager_init(&mgr);
    nx_log_init(&log);
    NX_CHECK_INT(open_sink_for_tmp(&log, root), NX_OK);
    nx_manager_set_log_sink(&mgr, &log);
    NX_REQUIRE_INT(pipe(outpipe), 0);
    NX_REQUIRE_INT(pipe(errpipe), 0);
    (void)fcntl(outpipe[0], F_SETFL, fcntl(outpipe[0], F_GETFL, 0) | O_NONBLOCK);
    (void)fcntl(errpipe[0], F_SETFL, fcntl(errpipe[0], F_GETFL, 0) | O_NONBLOCK);
    nx_output_init(&out);
    out.fd[0] = outpipe[0];
    out.fd[1] = errpipe[0];
    out.pid = 12345;
    (void)close(outpipe[1]); /* stdout reaches EOF immediately. */
    outpipe[1] = -1;
    nx_output_set_flush_grace_ms(50);

    (void)clock_gettime(CLOCK_MONOTONIC, &before);
    (void)nx_output_flush(&mgr, &out, "service", "eof-stream", 1024u * 1024u);
    (void)clock_gettime(CLOCK_MONOTONIC, &after);
    NX_CHECK((after.tv_sec - before.tv_sec) * 1000000L +
             (after.tv_nsec - before.tv_nsec) / 1000L < 500000L);
    NX_CHECK(file_contains(log_path, "service-output-abandoned"));

    nx_output_set_flush_grace_ms(2000);
    (void)close(errpipe[1]);
    errpipe[1] = -1;
    nx_output_close(&out);
    nx_log_close(&log);
}

/* Runtime load is what attaches the sink in production; verify that wiring
 * rather than only calling the manager setter directly. */
static void nx_test_runtime_wires_service_sink(void)
{
    char root[256];
    char state[320];
    char control[384];
    char log_path[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "output-runtime")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(log_path, sizeof(log_path), "%s/manager.log", root);
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'echo runtime-out; sleep 30'\n"
                          "TimeoutStopSec=2\n"));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, log_path, control), NX_OK);
    NX_CHECK_INT(nx_manager_start(&runtime.manager, "app"), NX_OK);
    NX_CHECK(wait_log(&runtime.manager, log_path, "\"msg\":\"runtime-out\""));
    NX_CHECK_INT(nx_manager_stop(&runtime.manager, "app"), NX_OK);
    (void)nx_runtime_poll(&runtime, 0);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_service_stdout_stderr);
    NX_RUN(nx_test_overlong_line_does_not_poison_stream);
    NX_RUN(nx_test_instance_output_to_sink_and_raw_file);
    NX_RUN(nx_test_instance_exit_drains_queued_tail);
    NX_RUN(nx_test_instance_external_writer_closes_across_polls);
    NX_RUN(nx_test_instance_setsid_descendant_bounded);
    NX_RUN(nx_test_flush_single_stream_eof_is_bounded);
    NX_RUN(nx_test_runtime_wires_service_sink);
    NX_TEST_END();
}
