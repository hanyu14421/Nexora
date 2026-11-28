#define _POSIX_C_SOURCE 200809L

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    char buf[64];
    const char *id = argc > 1 ? argv[1] : "?";
    const char *exit_text = getenv("NX_CONN_EXIT");
    const char *ctx = getenv("CTX_ENV");
    int fd = getenv("LISTEN_FDS") != NULL ? 3 : 0;
    ssize_t n;

    (void)printf("instance=%s argv0=%s listen_fds=%s fd=%d fdok=%d ctx=%s\n", id,
                 argv[0] == NULL ? "" : argv[0],
                 getenv("LISTEN_FDS") == NULL ? "" : getenv("LISTEN_FDS"), fd,
                 fcntl(fd, F_GETFD), ctx == NULL ? "" : ctx);
    (void)fflush(stdout);
    if (exit_text != NULL) {
        return atoi(exit_text);
    }
    n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 0) {
        return 1;
    }
    if (write(fd, buf, (size_t)n) < 0) {
        return 1;
    }
    return 0;
}
