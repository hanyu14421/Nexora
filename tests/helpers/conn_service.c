#define _POSIX_C_SOURCE 200809L

/* Accept=yes per-connection handler. systemd style receives the connected
 * socket as fd 3 with LISTEN_FDS=1; s6 style receives it on stdin. It echoes
 * one message, records the observed layout, and exits. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int main(void)
{
    const char *listen_fds = getenv("LISTEN_FDS");
    const char *names = getenv("LISTEN_FDNAMES");
    const char *log_path = getenv("NX_CONN_LOG");
    const char *style = "stdin";
    int fd = 0;
    int family = 0;
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    struct timeval tv = {2, 0};
    char buf[128];
    ssize_t n;

    if (listen_fds != NULL && strcmp(listen_fds, "1") == 0) {
        style = "fd3";
        fd = 3;
    } else if (listen_fds != NULL) {
        return 9;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    memset(&ss, 0, sizeof(ss));
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) != 0) {
        return 10;
    }
    family = ss.ss_family;
    if (log_path != NULL) {
        FILE *f = fopen(log_path, "a");
        if (f != NULL) {
            (void)fprintf(f, "style=%s fd=%d family=%d listen_fds=%s names=%s\n", style, fd,
                          family, listen_fds == NULL ? "" : listen_fds,
                          names == NULL ? "" : names);
            (void)fclose(f);
        }
    }
    n = read(fd, buf, sizeof(buf) - 2);
    if (n <= 0) {
        return 11;
    }
    buf[n] = '\n';
    buf[n + 1] = '\0';
    if (write(fd, buf, (size_t)n + 1) < 0) {
        return 12;
    }
    return 0;
}
