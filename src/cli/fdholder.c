#define _POSIX_C_SOURCE 200809L

#include "frontends.h"
#include "nexora/activation/fdholder.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static int usage(void)
{
    (void)fprintf(stderr,
                  "usage:\n"
                  "  nx-fdholder serve PATH [-i DIR | -x FILE] [--rules PATH]\n"
                  "  nx-fdholder store PATH ID [--fd N] [--ttl-ms N]\n"
                  "  nx-fdholder retrieve PATH ID [--consume] [-- COMMAND...]\n"
                  "  nx-fdholder delete PATH ID\n"
                  "  nx-fdholder list PATH\n"
                  "  nx-fdholder getdump PATH\n"
                  "  nx-fdholder setdump PATH ID FD [ID FD...]\n"
                  "  nx-fdholder transferdump FROM TO\n"
                  "  nx-fdholder store-many PATH ID FD [ID FD...] [--ttl-ms N]\n"
                  "  nx-fdholder bind PATH ID ADDRESS\n"
                  "address: unix:/path | unixgram:/path | tcp:HOST:PORT | udp:HOST:PORT\n");
    return 2;
}

static int cmd_serve(int argc, char **argv)
{
    nx_fdholder holder;
    struct sigaction sa;
    nx_error err;
    const char *rules = NULL;
    const char *rules_file = NULL;
    const char *path = argv[2];
    int i;

    for (i = 3; i < argc; i++) {
        if ((strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "--rules") == 0) &&
            i + 1 < argc && rules == NULL) {
            rules = argv[++i];
        } else if ((strcmp(argv[i], "-x") == 0 || strcmp(argv[i], "--rules-file") == 0) &&
                   i + 1 < argc && rules_file == NULL) {
            rules_file = argv[++i];
        } else {
            return usage();
        }
    }
    if (rules != NULL && rules_file != NULL) {
        return usage();
    }
    err = nx_fdholder_open_rules(&holder, path, rules_file != NULL ? rules_file : rules);
    if (err != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: %s\n", holder.last_error);
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    (void)sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);
    while (!stop_requested) {
        bool served = false;
        if (nx_fdholder_step(&holder, 1000, &served) != NX_OK) {
            (void)fprintf(stderr, "nx-fdholder: %s\n", holder.last_error);
        }
    }
    nx_fdholder_close(&holder);
    return 0;
}

static int parse_fd(const char *text, int *out)
{
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == NULL || *end != '\0' || value < 0 || value > 1024) {
        return -1;
    }
    *out = (int)value;
    return 0;
}

static int cmd_store(int argc, char **argv)
{
    int fd = 0;
    uint64_t ttl = 0;
    int i;
    for (i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0 && i + 1 < argc) {
            if (parse_fd(argv[++i], &fd) != 0) {
                return usage();
            }
        } else if (strcmp(argv[i], "--ttl-ms") == 0 && i + 1 < argc) {
            ttl = (uint64_t)strtoull(argv[++i], NULL, 10);
        } else {
            return usage();
        }
    }
    if (nx_fdholder_store(argv[1], argv[2], fd, ttl) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: store failed\n");
        return 1;
    }
    return 0;
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
/* fd 0 is the intended exec-time stdin of the child, not a leak: the CLI
 * process either execs away or exits after reporting failure. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#endif
static int cmd_retrieve(int argc, char **argv)
{
    int fd = -1;
    bool consume = false;
    int command_at = -1;
    int i;
    for (i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--consume") == 0) {
            consume = true;
        } else if (strcmp(argv[i], "--") == 0) {
            command_at = i + 1;
            break;
        } else {
            return usage();
        }
    }
    if (nx_fdholder_retrieve(argv[1], argv[2], consume, &fd) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: retrieve failed\n");
        return 1;
    }
    if (command_at < 0) {
        (void)printf("%d\n", fd);
        return 0;
    }
    if (command_at >= argc) {
        close(fd);
        return usage();
    }
    if (dup2(fd, STDIN_FILENO) < 0) {
        close(fd);
        return 1;
    }
    if (fd != STDIN_FILENO) {
        close(fd);
    }
    execvp(argv[command_at], &argv[command_at]);
    (void)fprintf(stderr, "nx-fdholder: exec failed: %s\n", strerror(errno));
    return 1;
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif

static int cmd_getdump(const char *path)
{
    char ids[NX_FDHOLDER_MAX][NX_FDHOLDER_ID_MAX];
    int fds[NX_FDHOLDER_MAX];
    size_t count = 0;
    size_t i;
    if (nx_fdholder_getdump(path, ids, fds, NX_FDHOLDER_MAX, &count) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: getdump failed\n");
        return 1;
    }
    for (i = 0; i < count; i++) {
        (void)printf("%s %d\n", ids[i], fds[i]);
        close(fds[i]);
    }
    return 0;
}

static int collect_pairs(int argc, char **argv, int first, const char **ids, int fds[], size_t *count,
                         uint64_t *ttl)
{
    int i;
    *count = 0;
    for (i = first; i < argc; i++) {
        if (strcmp(argv[i], "--ttl-ms") == 0 && i + 1 < argc) {
            *ttl = (uint64_t)strtoull(argv[++i], NULL, 10);
            continue;
        }
        if (i + 1 >= argc || *count >= NX_FDHOLDER_MAX) {
            return -1;
        }
        ids[*count] = argv[i];
        if (parse_fd(argv[i + 1], &fds[*count]) != 0) {
            return -1;
        }
        (*count)++;
        i++;
    }
    return *count > 0 ? 0 : -1;
}

static int cmd_setdump(int argc, char **argv)
{
    const char *ids[NX_FDHOLDER_MAX];
    int fds[NX_FDHOLDER_MAX];
    size_t count = 0;
    uint64_t ttl = 0;
    if (collect_pairs(argc, argv, 3, ids, fds, &count, &ttl) != 0) {
        return usage();
    }
    if (nx_fdholder_setdump(argv[1], ids, fds, count) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: setdump failed\n");
        return 1;
    }
    return 0;
}

static int cmd_store_many(int argc, char **argv)
{
    const char *ids[NX_FDHOLDER_MAX];
    int fds[NX_FDHOLDER_MAX];
    size_t count = 0;
    uint64_t ttl = 0;
    if (collect_pairs(argc, argv, 3, ids, fds, &count, &ttl) != 0) {
        return usage();
    }
    if (nx_fdholder_store_many(argv[1], ids, fds, count, ttl) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: store-many failed\n");
        return 1;
    }
    return 0;
}

static int cmd_transferdump(const char *from, const char *to)
{
    char ids[NX_FDHOLDER_MAX][NX_FDHOLDER_ID_MAX];
    int fds[NX_FDHOLDER_MAX];
    const char *names[NX_FDHOLDER_MAX];
    size_t count = 0;
    size_t i;
    if (nx_fdholder_getdump(from, ids, fds, NX_FDHOLDER_MAX, &count) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: getdump failed\n");
        return 1;
    }
    for (i = 0; i < count; i++) {
        names[i] = ids[i];
    }
    if (count > 0 && nx_fdholder_setdump(to, names, fds, count) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: setdump failed\n");
        for (i = 0; i < count; i++) {
            close(fds[i]);
        }
        return 1;
    }
    for (i = 0; i < count; i++) {
        close(fds[i]);
    }
    (void)printf("transferred %zu descriptors\n", count);
    return 0;
}

static int cmd_list(const char *path)
{
    char ids[64][NX_FDHOLDER_ID_MAX];
    size_t count = 0;
    size_t i;
    if (nx_fdholder_list(path, ids, 64, &count) != NX_OK) {
        (void)fprintf(stderr, "nx-fdholder: list failed\n");
        return 1;
    }
    for (i = 0; i < count; i++) {
        (void)printf("%s\n", ids[i]);
    }
    return 0;
}

static int open_unix(const char *path, bool datagram)
{
    struct sockaddr_un addr;
    int fd;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, (datagram ? SOCK_DGRAM : SOCK_STREAM) | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    {
        struct stat st;
        if (lstat(path, &st) == 0) {
            if (!S_ISSOCK(st.st_mode)) {
                close(fd);
                return -1;
            }
            (void)unlink(path);
        }
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        (!datagram && listen(fd, 128) != 0)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int open_inet(const char *host, const char *port, bool datagram)
{
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    struct addrinfo *it;
    int fd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = datagram ? SOCK_DGRAM : SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    if (getaddrinfo(host[0] == '\0' ? NULL : host, port, &hints, &result) != 0) {
        return -1;
    }
    for (it = result; it != NULL; it = it->ai_next) {
        int one = socket(it->ai_family, it->ai_socktype | SOCK_CLOEXEC, it->ai_protocol);
        int on = 1;
        if (one < 0) {
            continue;
        }
        (void)setsockopt(one, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        if (bind(one, it->ai_addr, it->ai_addrlen) == 0 &&
            (datagram || listen(one, 128) == 0)) {
            fd = one;
            break;
        }
        close(one);
    }
    freeaddrinfo(result);
    return fd;
}

static int parse_address(const char *address, int *fd, char *cleanup, size_t cap)
{
    cleanup[0] = '\0';
    if (strncmp(address, "unix:", 5) == 0) {
        *fd = open_unix(address + 5, false);
        (void)snprintf(cleanup, cap, "%s", address + 5);
        return *fd < 0 ? -1 : 0;
    }
    if (strncmp(address, "unixgram:", 9) == 0) {
        *fd = open_unix(address + 9, true);
        (void)snprintf(cleanup, cap, "%s", address + 9);
        return *fd < 0 ? -1 : 0;
    }
    if (strncmp(address, "tcp:", 4) == 0 || strncmp(address, "udp:", 4) == 0) {
        const char *rest = address + 4;
        bool datagram = address[0] == 'u';
        char host[128];
        char port[32];
        const char *colon;
        size_t host_len;
        if (rest[0] == '[') {
            const char *end = strchr(rest, ']');
            if (end == NULL || end[1] != ':') {
                return -1;
            }
            host_len = (size_t)(end - rest - 1);
            if (host_len >= sizeof(host)) {
                return -1;
            }
            memcpy(host, rest + 1, host_len);
            host[host_len] = '\0';
            (void)snprintf(port, sizeof(port), "%s", end + 2);
        } else {
            colon = strrchr(rest, ':');
            if (colon == NULL) {
                return -1;
            }
            host_len = (size_t)(colon - rest);
            if (host_len >= sizeof(host)) {
                return -1;
            }
            memcpy(host, rest, host_len);
            host[host_len] = '\0';
            (void)snprintf(port, sizeof(port), "%s", colon + 1);
        }
        *fd = open_inet(host, port, datagram);
        return *fd < 0 ? -1 : 0;
    }
    return -1;
}

static int cmd_bind(const char *path, const char *id, const char *address)
{
    char cleanup[256];
    int fd = -1;
    int rc;
    if (parse_address(address, &fd, cleanup, sizeof(cleanup)) != 0) {
        (void)fprintf(stderr, "nx-fdholder: cannot bind %s\n", address);
        return 1;
    }
    rc = nx_fdholder_store(path, id, fd, 0);
    close(fd);
    if (rc != NX_OK) {
        if (cleanup[0] != '\0') {
            (void)unlink(cleanup);
        }
        (void)fprintf(stderr, "nx-fdholder: store failed\n");
        return 1;
    }
    return 0;
}

int nx_fdholder_cli(int argc, char **argv)
{
    if (argc < 3) {
        return usage();
    }
    if (strcmp(argv[1], "serve") == 0) {
        return cmd_serve(argc, argv);
    }
    if (argc < 4) {
        return usage();
    }
    if (strcmp(argv[1], "store") == 0) {
        return cmd_store(argc, argv);
    }
    if (strcmp(argv[1], "retrieve") == 0) {
        return cmd_retrieve(argc, argv);
    }
    if (strcmp(argv[1], "delete") == 0) {
        return nx_fdholder_delete(argv[2], argv[3]) == NX_OK ? 0 : 1;
    }
    if (strcmp(argv[1], "list") == 0) {
        return cmd_list(argv[2]);
    }
    if (strcmp(argv[1], "getdump") == 0 && argc == 3) {
        return cmd_getdump(argv[2]);
    }
    if (strcmp(argv[1], "setdump") == 0 && argc >= 5) {
        return cmd_setdump(argc, argv);
    }
    if (strcmp(argv[1], "store-many") == 0 && argc >= 5) {
        return cmd_store_many(argc, argv);
    }
    if (strcmp(argv[1], "transferdump") == 0 && argc == 4) {
        return cmd_transferdump(argv[2], argv[3]);
    }
    if (strcmp(argv[1], "bind") == 0 && argc == 5) {
        return cmd_bind(argv[2], argv[3], argv[4]);
    }
    return usage();
}

#ifdef NX_FRONTEND_STANDALONE
int main(int argc, char **argv)
{
    return nx_fdholder_cli(argc, argv);
}
#endif
