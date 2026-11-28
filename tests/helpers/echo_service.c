#define _POSIX_C_SOURCE 200809L

/* Socket-activated test service. It expects fd 3.. and echoes one message.
 * NX_ECHO_LOG receives a line with the fds/type/domain/names it observed. */

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define MAX_FDS 8

int main(void)
{
    const char *count_env = getenv("LISTEN_FDS");
    const char *names = getenv("LISTEN_FDNAMES");
    const char *log_path = getenv("NX_ECHO_LOG");
    int count = count_env == NULL ? 0 : atoi(count_env);
    int first_type = 0;
    int first_family = 0;
    struct pollfd pfds[MAX_FDS];
    int i;
    int ready;

    if (count <= 0 || count > MAX_FDS) {
        return 9;
    }
    for (i = 0; i < count; i++) {
        int type = 0;
        int family = 0;
        socklen_t len = sizeof(type);
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);

        if (getsockopt(3 + i, SOL_SOCKET, SO_TYPE, &type, &len) != 0) {
            return 10;
        }
        memset(&ss, 0, sizeof(ss));
        if (getsockname(3 + i, (struct sockaddr *)&ss, &slen) != 0) {
            return 11;
        }
        family = ss.ss_family;
        if (i == 0) {
            first_type = type;
            first_family = family;
        }
        pfds[i].fd = 3 + i;
        pfds[i].events = POLLIN;
        pfds[i].revents = 0;
    }
    if (log_path != NULL) {
        FILE *f = fopen(log_path, "a");
        if (f != NULL) {
            (void)fprintf(f, "fds=%d type=%d family=%d names=%s\n", count, first_type, first_family,
                          names == NULL ? "" : names);
            (void)fclose(f);
        }
    }
    ready = poll(pfds, (nfds_t)count, 5000);
    if (ready <= 0) {
        return 18;
    }
    for (i = 0; i < count; i++) {
        int type = 0;
        socklen_t len = sizeof(type);
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);

        if ((pfds[i].revents & POLLIN) == 0) {
            continue;
        }
        if (getsockopt(pfds[i].fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0 ||
            getsockname(pfds[i].fd, (struct sockaddr *)&ss, &slen) != 0) {
            return 12;
        }
        if (type == SOCK_STREAM) {
            int peer = accept(pfds[i].fd, NULL, NULL);
            char buf[128];
            ssize_t n;
            if (peer < 0) {
                return 13;
            }
            n = read(peer, buf, sizeof(buf) - 2);
            if (n <= 0) {
                close(peer);
                return 14;
            }
            buf[n] = '\n';
            buf[n + 1] = '\0';
            if (write(peer, buf, (size_t)n + 1) < 0) {
                close(peer);
                return 15;
            }
            close(peer);
            return 0;
        }
        if (type == SOCK_DGRAM) {
            char buf[128];
            struct sockaddr_storage peer;
            socklen_t plen = sizeof(peer);
            ssize_t n = recvfrom(pfds[i].fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&peer,
                                 &plen);
            if (n <= 0) {
                return 16;
            }
            if (sendto(pfds[i].fd, buf, (size_t)n, 0, (struct sockaddr *)&peer, plen) < 0) {
                return 17;
            }
            return 0;
        }
    }
    return 19;
}
