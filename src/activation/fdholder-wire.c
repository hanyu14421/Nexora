#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* The deadline is per-thread: one connection handler must not borrow another
 * thread's absolute timeout. 0 still means unbounded for internal clients. */
static _Thread_local uint64_t wire_deadline_ms;

void nx_fdh_wire_set_deadline(uint64_t deadline_ms)
{
    wire_deadline_ms = deadline_ms;
}

static uint64_t wire_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* Returns false when the absolute deadline expired. deadline 0 keeps the old
 * unbounded blocking behaviour for internal clients. */
static bool wire_wait(int fd, short events)
{
    struct pollfd pfd;
    int timeout;

    if (wire_deadline_ms == 0) {
        return true;
    }
    for (;;) {
        uint64_t now = wire_now_ms();
        if (now >= wire_deadline_ms) {
            errno = ETIMEDOUT;
            return false;
        }
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        timeout = (int)(wire_deadline_ms - now);
        if (timeout > 1000) {
            timeout = 1000;
        }
        if (poll(&pfd, 1, timeout) > 0) {
            return true;
        }
        if (errno != EINTR) {
            return false;
        }
    }
}

static ssize_t read_exact(int fd, void *buf, size_t len)
{
    size_t used = 0;
    while (used < len) {
        ssize_t n;
        if (!wire_wait(fd, POLLIN)) {
            return -1;
        }
        n = recv(fd, (char *)buf + used, len - used,
                 wire_deadline_ms != 0 ? MSG_DONTWAIT : 0);
        if (n < 0 && (errno == EINTR || (wire_deadline_ms != 0 &&
                                         (errno == EAGAIN || errno == EWOULDBLOCK)))) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        used += (size_t)n;
    }
    return (ssize_t)used;
}

static int send_all(int fd, const void *buf, size_t len)
{
    size_t used = 0;

    while (used < len) {
        ssize_t n;
        if (!wire_wait(fd, POLLOUT)) {
            return -1;
        }
        n = send(fd, (const char *)buf + used, len - used,
                 MSG_NOSIGNAL | (wire_deadline_ms != 0 ? MSG_DONTWAIT : 0));
        if (n < 0 && (errno == EINTR || (wire_deadline_ms != 0 &&
                                         (errno == EAGAIN || errno == EWOULDBLOCK)))) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        used += (size_t)n;
    }
    return 0;
}

int nx_fdh_wire_send_all(int fd, const void *buf, size_t len)
{
    return send_all(fd, buf, len);
}

static int send_header(int fd, const unsigned char header[], size_t len, const int fds[],
                       size_t nfds)
{
    size_t used = 0;
    bool first = true;

    while (used < len) {
        struct iovec iov;
        struct msghdr msg;
        union {
            struct cmsghdr align;
            unsigned char buf[CMSG_SPACE(NX_FDHOLDER_WIRE_FDS_MAX * sizeof(int))];
        } control;
        ssize_t n;

        memset(&msg, 0, sizeof(msg));
        iov.iov_base = (void *)(header + used);
        iov.iov_len = len - used;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        if (first && nfds > 0) {
            struct cmsghdr *cmsg;
            size_t i;
            memset(&control, 0, sizeof(control));
            msg.msg_control = control.buf;
            msg.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
            cmsg = CMSG_FIRSTHDR(&msg);
            if (cmsg == NULL) {
                return -1;
            }
            cmsg->cmsg_level = SOL_SOCKET;
            cmsg->cmsg_type = SCM_RIGHTS;
            cmsg->cmsg_len = CMSG_LEN(nfds * sizeof(int));
            for (i = 0; i < nfds; i++) {
                memcpy((unsigned char *)CMSG_DATA(cmsg) + i * sizeof(int), &fds[i],
                       sizeof(int));
            }
        }
        if (!wire_wait(fd, POLLOUT)) {
            return -1;
        }
        n = sendmsg(fd, &msg,
                    MSG_NOSIGNAL | (wire_deadline_ms != 0 ? MSG_DONTWAIT : 0));
        if (n < 0 && (errno == EINTR || (wire_deadline_ms != 0 &&
                                         (errno == EAGAIN || errno == EWOULDBLOCK)))) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        used += (size_t)n;
        first = false;
    }
    return 0;
}

int nx_fdh_frame_send(int fd, const void *payload, size_t len, const int fds[], size_t nfds)
{
    unsigned char header[NX_FDHOLDER_WIRE_HEADER];

    if (len > UINT32_MAX || nfds > NX_FDHOLDER_WIRE_FDS_MAX) {
        return -1;
    }
    header[0] = (unsigned char)(len >> 24);
    header[1] = (unsigned char)(len >> 16);
    header[2] = (unsigned char)(len >> 8);
    header[3] = (unsigned char)len;
    header[4] = (unsigned char)(nfds >> 8);
    header[5] = (unsigned char)nfds;
    if (send_header(fd, header, sizeof(header), fds, nfds) != 0) {
        return -1;
    }
    if (len > 0 && send_all(fd, payload, len) != 0) {
        return -1;
    }
    return 0;
}

/* Walks the control buffer without CMSG_NXTHDR. musl expands that macro into a
 * signed pointer-difference comparison, which trips -Wsign-compare under the
 * project's -Werror Clang builds. The bounds checks below are the same ones
 * the macro performs, expressed in size_t. */
static struct cmsghdr *next_cmsg(struct msghdr *msg, struct cmsghdr *c)
{
    unsigned char *base = msg->msg_control;
    size_t total = msg->msg_controllen;
    size_t off;
    size_t raw;
    size_t aligned;

    if (base == NULL || total < sizeof(struct cmsghdr)) {
        return NULL;
    }
    if (c == NULL) {
        return (struct cmsghdr *)base;
    }
    off = (size_t)((unsigned char *)c - base);
    if (off > total) {
        return NULL;
    }
    raw = (size_t)c->cmsg_len;
    if (raw < sizeof(struct cmsghdr) || raw > total - off) {
        return NULL;
    }
    aligned = CMSG_ALIGN(raw);
    if (aligned > total - off || total - off - aligned < sizeof(struct cmsghdr)) {
        return NULL;
    }
    return (struct cmsghdr *)(base + off + aligned);
}

static size_t collect_fds(struct msghdr *msg, int fds[], size_t max, bool *overflow)
{
    size_t got = 0;

    *overflow = false;
    for (struct cmsghdr *c = next_cmsg(msg, NULL); c != NULL; c = next_cmsg(msg, c)) {
        size_t avail;
        size_t take;
        size_t i;

        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
            (size_t)c->cmsg_len < (size_t)CMSG_LEN(0)) {
            continue;
        }
        avail = ((size_t)c->cmsg_len - (size_t)CMSG_LEN(0)) / sizeof(int);
        take = avail;
        if (got + take > max) {
            take = max - got;
            *overflow = true;
        }
        for (i = 0; i < take; i++) {
            memcpy(&fds[got + i], (unsigned char *)CMSG_DATA(c) + i * sizeof(int),
                   sizeof(int));
        }
        for (i = take; i < avail; i++) {
            int extra;
            memcpy(&extra, (unsigned char *)CMSG_DATA(c) + i * sizeof(int), sizeof(int));
            close(extra);
        }
        got += take;
    }
    return got;
}

static int recv_fail(int fds[], size_t *nfds)
{
    nx_fdh_close_fds(fds, *nfds);
    *nfds = 0;
    return -1;
}

int nx_fdh_frame_recv(int fd, char *payload, size_t cap, size_t *len, int fds[], size_t *nfds)
{
    unsigned char header[NX_FDHOLDER_WIRE_HEADER];
    struct iovec iov;
    struct msghdr msg;
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(NX_FDHOLDER_WIRE_FDS_MAX * sizeof(int))];
    } control;
    size_t total;
    size_t declared;
    bool overflow = false;
    ssize_t n;

    *nfds = 0;
    memset(&msg, 0, sizeof(msg));
    memset(&control, 0, sizeof(control));
    iov.iov_base = header;
    iov.iov_len = sizeof(header);
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    for (;;) {
        int flags = MSG_CMSG_CLOEXEC;
        if (wire_deadline_ms != 0) {
            if (!wire_wait(fd, POLLIN)) {
                return recv_fail(fds, nfds);
            }
            flags |= MSG_DONTWAIT;
        }
        n = recvmsg(fd, &msg, flags);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        break;
    }
    if (n <= 0) {
        return recv_fail(fds, nfds);
    }
    /* Extract FDs before any fallible header/payload read. A short header
     * must not leave kernel-installed descriptors unregistered. */
    *nfds = collect_fds(&msg, fds, NX_FDHOLDER_WIRE_FDS_MAX, &overflow);
    if ((msg.msg_flags & MSG_CTRUNC) != 0) {
        return recv_fail(fds, nfds);
    }
    if ((size_t)n < NX_FDHOLDER_WIRE_HEADER &&
        read_exact(fd, header + n, NX_FDHOLDER_WIRE_HEADER - (size_t)n) !=
            (ssize_t)(NX_FDHOLDER_WIRE_HEADER - (size_t)n)) {
        return recv_fail(fds, nfds);
    }
    total = ((size_t)header[0] << 24) | ((size_t)header[1] << 16) |
            ((size_t)header[2] << 8) | (size_t)header[3];
    declared = ((size_t)header[4] << 8) | (size_t)header[5];
    if (overflow || declared > NX_FDHOLDER_WIRE_FDS_MAX || declared != *nfds) {
        return recv_fail(fds, nfds);
    }
    if (total > cap) {
        return recv_fail(fds, nfds);
    }
    if (total > 0 && read_exact(fd, payload, total) != (ssize_t)total) {
        return recv_fail(fds, nfds);
    }
    *len = total;
    return 0;
}

int nx_fdh_reply(int fd, int error)
{
    unsigned char e = (unsigned char)(error < 0 ? EPROTO : error);
    return nx_fdh_frame_send(fd, &e, 1, NULL, 0);
}

void nx_fdh_close_fds(int fds[], size_t nfds)
{
    size_t i;
    for (i = 0; i < nfds; i++) {
        if (fds[i] >= 0) {
            close(fds[i]);
            fds[i] = -1;
        }
    }
}
