#ifndef NEXORA_FUZZ_SYSTEM_FDHOLDER_H
#define NEXORA_FUZZ_SYSTEM_FDHOLDER_H

#include "nexora/activation/fdholder.h"

#include <signal.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Run one holder client in a child while the parent serves the protocol. The
 * child result is its exit status: 0 means the client call succeeded and any
 * returned descriptor was usable. */
static bool system_holder_client(nx_fdholder *holder, pid_t child)
{
    bool done = false;
    int status = 0;
    unsigned i;

    for (i = 0; i < 500u; i++) {
        bool served = false;

        (void)nx_fdholder_step(holder, 1, &served);
        if (waitpid(child, &status, WNOHANG) == child) {
            done = true;
            break;
        }
    }
    if (!done) {
        (void)kill(child, SIGKILL);
        (void)waitpid(child, &status, 0);
    }
    return done && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool system_holder_store(nx_fdholder *holder, const char *path)
{
    int sv[2];
    pid_t child;

    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        return false;
    }
    child = fork();
    if (child == 0) {
        nx_error err;

        (void)close(sv[0]);
        err = nx_fdholder_store(path, "fuzz", sv[1], 0);
        (void)close(sv[1]);
        _exit(err == NX_OK ? 0 : 1);
    }
    if (child < 0) {
        (void)close(sv[0]);
        (void)close(sv[1]);
        return false;
    }
    (void)close(sv[1]);
    {
        bool ok = system_holder_client(holder, child);

        (void)close(sv[0]);
        return ok;
    }
}

static bool system_holder_retrieve(nx_fdholder *holder, const char *path)
{
    pid_t child = fork();

    if (child == 0) {
        int fd = -1;
        nx_error err = nx_fdholder_retrieve(path, "fuzz", false, &fd);

        if (err == NX_OK && fd >= 0) {
            (void)close(fd);
            _exit(0);
        }
        _exit(1);
    }
    if (child < 0) {
        return false;
    }
    return system_holder_client(holder, child);
}

static bool system_holder_list(nx_fdholder *holder, const char *path)
{
    pid_t child = fork();

    if (child == 0) {
        char ids[4][NX_FDHOLDER_ID_MAX];
        size_t count = 0;
        nx_error err = nx_fdholder_list(path, ids, 4, &count);

        _exit(err == NX_OK && count == 1 ? 0 : 1);
    }
    if (child < 0) {
        return false;
    }
    return system_holder_client(holder, child);
}

static bool system_holder_getdump(nx_fdholder *holder, const char *path)
{
    pid_t child = fork();

    if (child == 0) {
        char ids[4][NX_FDHOLDER_ID_MAX];
        int fds[4];
        size_t count = 0;
        size_t i;
        nx_error err = nx_fdholder_getdump(path, ids, fds, 4, &count);

        if (err == NX_OK && count == 1) {
            for (i = 0; i < count; i++) {
                (void)close(fds[i]);
            }
            _exit(0);
        }
        _exit(1);
    }
    if (child < 0) {
        return false;
    }
    return system_holder_client(holder, child);
}

static bool system_holder_delete(nx_fdholder *holder, const char *path)
{
    pid_t child = fork();

    if (child == 0) {
        _exit(nx_fdholder_delete(path, "fuzz") == NX_OK ? 0 : 1);
    }
    if (child < 0) {
        return false;
    }
    return system_holder_client(holder, child);
}

#endif /* NEXORA_FUZZ_SYSTEM_FDHOLDER_H */
