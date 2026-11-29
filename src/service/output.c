#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define NX_OUTPUT_PIPE_BYTES (1024u * 1024u)
#define NX_OUTPUT_READ_CHUNK 4096u
#define NX_OUTPUT_POLL_BUDGET (64u * 1024u)
#define NX_OUTPUT_FLUSH_GRACE_MS 2000u

static unsigned output_flush_grace_ms = NX_OUTPUT_FLUSH_GRACE_MS;

void nx_output_set_flush_grace_ms(unsigned ms)
{
    output_flush_grace_ms = ms == 0 ? NX_OUTPUT_FLUSH_GRACE_MS : ms;
}

void nx_output_init(nx_service_output *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->fd[0] = -1;
    out->fd[1] = -1;
    out->raw_fd = -1;
    out->pid = -1;
}

bool nx_output_enabled(const nx_manager *mgr)
{
    return mgr != NULL && mgr->log != NULL && mgr->log->fd >= 0;
}

static void close_fd(int *fd)
{
    if (*fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

nx_error nx_output_open(nx_service_output *out, int raw_fd, int *child_stdout,
                        int *child_stderr, pid_t pid)
{
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};

    if (out == NULL || child_stdout == NULL || child_stderr == NULL) {
        if (raw_fd >= 0) {
            (void)close(raw_fd);
        }
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_output_init(out);
    if (pipe2(out_pipe, O_CLOEXEC) != 0) {
        if (raw_fd >= 0) {
            (void)close(raw_fd);
        }
        return NX_ERR_IO;
    }
    if (pipe2(err_pipe, O_CLOEXEC) != 0) {
        int saved = errno;
        close_fd(&out_pipe[0]);
        close_fd(&out_pipe[1]);
        if (raw_fd >= 0) {
            (void)close(raw_fd);
        }
        errno = saved;
        return NX_ERR_IO;
    }
    /* The child keeps blocking write semantics so normal output is not lost.
     * Only the manager's read ends are nonblocking. A large pipe buffer gives
     * the single-threaded poll loop room between drains; if it fills, the
     * service experiences backpressure rather than silently losing output. */
    (void)fcntl(out_pipe[0], F_SETFL, fcntl(out_pipe[0], F_GETFL, 0) | O_NONBLOCK);
    (void)fcntl(err_pipe[0], F_SETFL, fcntl(err_pipe[0], F_GETFL, 0) | O_NONBLOCK);
    (void)fcntl(out_pipe[0], F_SETPIPE_SZ, (int)NX_OUTPUT_PIPE_BYTES);
    (void)fcntl(err_pipe[0], F_SETPIPE_SZ, (int)NX_OUTPUT_PIPE_BYTES);

    out->fd[0] = out_pipe[0];
    out->fd[1] = err_pipe[0];
    out->raw_fd = raw_fd;
    out->pid = pid;
    *child_stdout = out_pipe[1];
    *child_stderr = err_pipe[1];
    return NX_OK;
}

void nx_output_close(nx_service_output *out)
{
    if (out == NULL) {
        return;
    }
    close_fd(&out->fd[0]);
    close_fd(&out->fd[1]);
    close_fd(&out->raw_fd);
    out->line_len[0] = 0;
    out->line_len[1] = 0;
    out->discarding[0] = false;
    out->discarding[1] = false;
    out->pid = -1;
}

static void mirror_raw(nx_service_output *out, const char *data, size_t len)
{
    size_t used = 0;

    if (out->raw_fd < 0) {
        return;
    }
    while (used < len) {
        ssize_t n = write(out->raw_fd, data + used, len - used);
        if (n > 0) {
            used += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

static void emit_line(nx_manager *mgr, nx_service_output *out, unsigned stream,
                      const char *module, const char *unit)
{
    nx_log_record record;
    char saved;
    size_t len = out->line_len[stream];

    if (out->discarding[stream]) {
        out->dropped_lines++;
        out->line_len[stream] = 0;
        out->discarding[stream] = false;
        return;
    }
    if (len == 0) {
        return;
    }
    if (out->line[stream][len - 1] == '\r') {
        len--;
    }
    saved = out->line[stream][len];
    out->line[stream][len] = '\0';
    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_INFO;
    record.module = module;
    record.unit = unit;
    record.type = "service-output";
    record.stream = stream == 0 ? "stdout" : "stderr";
    record.pid = out->pid > 0 ? out->pid : -1;
    record.message = out->line[stream];
    (void)nx_log_write(mgr->log, &record);
    out->line[stream][len] = saved;
    out->line_len[stream] = 0;
}

static void feed_bytes(nx_manager *mgr, nx_service_output *out, unsigned stream,
                       const char *module, const char *unit, const char *data, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\n') {
            emit_line(mgr, out, stream, module, unit);
            continue;
        }
        if (out->discarding[stream]) {
            continue;
        }
        if (out->line_len[stream] + 1 >= NX_LOG_LINE_MAX) {
            /* One overlong line cannot be framed without splitting it; drop
             * the whole line and count it instead of emitting a partial JSON
             * record. */
            out->discarding[stream] = true;
            continue;
        }
        out->line[stream][out->line_len[stream]++] = c;
    }
}

static unsigned drain_stream(nx_manager *mgr, nx_service_output *out, unsigned stream,
                             const char *module, const char *unit, size_t budget,
                             size_t *bytes_out)
{
    unsigned records = 0;
    size_t used = 0;
    char buf[NX_OUTPUT_READ_CHUNK];

    while (out->fd[stream] >= 0 && used < budget) {
        ssize_t n;
        size_t want = NX_OUTPUT_READ_CHUNK;

        if (want > budget - used) {
            want = budget - used;
        }
        n = read(out->fd[stream], buf, want);
        if (n > 0) {
            mirror_raw(out, buf, (size_t)n);
            feed_bytes(mgr, out, stream, module, unit, buf, (size_t)n);
            used += (size_t)n;
            if (bytes_out != NULL) {
                *bytes_out += (size_t)n;
            }
            continue;
        }
        if (n == 0) {
            unsigned before = out->line_len[stream] || out->discarding[stream];
            emit_line(mgr, out, stream, module, unit);
            close_fd(&out->fd[stream]);
            records += before ? 1u : 0u;
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        }
        emit_line(mgr, out, stream, module, unit);
        close_fd(&out->fd[stream]);
        break;
    }
    return records;
}

static unsigned output_drain_impl(nx_manager *mgr, nx_service_output *out,
                                  const char *module, const char *unit, size_t budget,
                                  size_t *bytes_out)
{
    unsigned records = 0;
    size_t share;

    if (mgr == NULL || out == NULL || mgr->log == NULL || mgr->log->fd < 0) {
        return 0;
    }
    if (budget == 0) {
        budget = NX_OUTPUT_POLL_BUDGET;
    }
    share = budget / 2u;
    records += drain_stream(mgr, out, 0, module, unit, share, bytes_out);
    records += drain_stream(mgr, out, 1, module, unit, budget - share, bytes_out);
    if (out->fd[0] < 0 && out->fd[1] < 0) {
        close_fd(&out->raw_fd);
    }
    return records;
}

unsigned nx_output_drain(nx_manager *mgr, nx_service_output *out,
                         const char *module, const char *unit, size_t budget)
{
    return output_drain_impl(mgr, out, module, unit, budget, NULL);
}

/* Drain everything already queued before an output owner is destroyed. The
 * pipe can hold up to NX_OUTPUT_PIPE_BYTES per stream, far more than one poll
 * budget. Loop until both streams hit EOF/EAGAIN or the safety ceiling; a
 * writer that keeps producing after the process-group was confirmed dead must
 * not pin the instance slot forever. */
void nx_output_abandon(nx_manager *mgr, nx_service_output *out,
                       const char *module, const char *unit, const char *message)
{
    nx_log_record record;

    out->dropped_lines++;
    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_WARN;
    record.module = module;
    record.unit = unit;
    record.type = "service-output-abandoned";
    record.pid = out->pid > 0 ? out->pid : -1;
    record.message = message;
    (void)nx_log_write(mgr->log, &record);
}

unsigned nx_output_flush(nx_manager *mgr, nx_service_output *out,
                         const char *module, const char *unit, size_t max_bytes)
{
    unsigned records = 0;
    size_t total = 0;
    uint64_t deadline;

    if (mgr == NULL || out == NULL) {
        return 0;
    }
    deadline = nx_mgr_now_ms() + output_flush_grace_ms;
    while (total < max_bytes && (out->fd[0] >= 0 || out->fd[1] >= 0)) {
        size_t got = 0;
        uint64_t now;
        struct pollfd pfd[2];
        int nfds = 0;
        int i;

        records += output_drain_impl(mgr, out, module, unit, NX_OUTPUT_POLL_BUDGET, &got);
        total += got;
        if (got > 0) {
            continue;
        }
        if (out->fd[0] < 0 && out->fd[1] < 0) {
            break;
        }
        /* EAGAIN is not EOF: a descendant that escaped the original process
         * group can still own the write end. Keep the read end briefly and
         * wait for real EOF; otherwise a closing instance silently drops the
         * tail. */
        now = nx_mgr_now_ms();
        if (now >= deadline) {
            nx_output_abandon(mgr, out, module, unit,
                             "output flush grace expired with writers still open");
            break;
        }
        for (i = 0; i < 2; i++) {
            if (out->fd[i] >= 0) {
                pfd[nfds].fd = out->fd[i];
                pfd[nfds].events = POLLIN;
                pfd[nfds].revents = 0;
                nfds++;
            }
        }
        (void)poll(pfd, (nfds_t)nfds, (int)(deadline - now));
    }
    if (total >= max_bytes && (out->fd[0] >= 0 || out->fd[1] >= 0)) {
        nx_output_abandon(mgr, out, module, unit,
                         "output flush ceiling reached; remaining stream closed");
    }
    return records;
}

void nx_mgr_drain_outputs(nx_manager *mgr)
{
    size_t i;

    if (mgr == NULL) {
        return;
    }
    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        if (svc->output.fd[0] >= 0 || svc->output.fd[1] >= 0) {
            (void)nx_output_drain(mgr, &svc->output, "service", svc->unit.name,
                                  NX_OUTPUT_POLL_BUDGET);
        }
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        nx_instance *inst = &mgr->instances[i];
        if (inst->output.fd[0] >= 0 || inst->output.fd[1] >= 0) {
            (void)nx_output_drain(mgr, &inst->output, "instance", inst->name,
                                  NX_OUTPUT_POLL_BUDGET);
        }
    }
}

void nx_manager_close_outputs(nx_manager *mgr)
{
    nx_mgr_close_outputs(mgr);
}

void nx_mgr_close_outputs(nx_manager *mgr)
{
    size_t i;

    if (mgr == NULL) {
        return;
    }
    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        (void)nx_output_flush(mgr, &svc->output, "service", svc->unit.name,
                              8u * 1024u * 1024u);
        nx_output_close(&svc->output);
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        nx_instance *inst = &mgr->instances[i];
        (void)nx_output_flush(mgr, &inst->output, "instance", inst->name,
                              8u * 1024u * 1024u);
        nx_output_close(&inst->output);
    }
}
