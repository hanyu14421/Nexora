#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "nexora/service/manager.h"

static void nx_test_null_start_arguments(void)
{
    NX_CHECK_INT(nx_manager_start_async(NULL, "web", NX_ACTIVATION_SOCKET),
                 NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_manager_start_runtime_async(NULL, "web", NX_ACTIVATION_SOCKET),
                 NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_manager_start_from(NULL, "web", NX_ACTIVATION_SOCKET),
                 NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_manager_start_activation(NULL, NULL), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_manager_start_activation_async(NULL, NULL), NX_ERR_INVALID_ARGUMENT);
}

static void expect_closed(int fd)
{
    NX_CHECK_INT(fcntl(fd, F_GETFD), -1);
    NX_CHECK_INT(errno, EBADF);
}

static void nx_test_null_manager_closes_packet(void)
{
    nx_activation_packet packet;
    int pipefd[2];

    NX_REQUIRE_INT(pipe(pipefd), 0);
    memset(&packet, 0, sizeof(packet));
    packet.kind = NX_ACTIVATION_SERVICE;
    packet.fds[0] = pipefd[0];
    packet.fd_count = 1;
    (void)snprintf(packet.service, sizeof(packet.service), "web");
    NX_CHECK_INT(nx_manager_start_activation(NULL, &packet), NX_ERR_INVALID_ARGUMENT);
    expect_closed(pipefd[0]);
    NX_CHECK_INT(packet.fd_count, 0);
    NX_CHECK_INT(packet.fds[0], -1);
    (void)close(pipefd[1]);

    NX_REQUIRE_INT(pipe(pipefd), 0);
    memset(&packet, 0, sizeof(packet));
    packet.kind = NX_ACTIVATION_CONNECTION;
    packet.fds[0] = pipefd[0];
    packet.fd_count = 1;
    (void)snprintf(packet.service, sizeof(packet.service), "web");
    NX_CHECK_INT(nx_manager_start_activation_async(NULL, &packet),
                 NX_ERR_INVALID_ARGUMENT);
    expect_closed(pipefd[0]);
    NX_CHECK_INT(packet.fd_count, 0);
    NX_CHECK_INT(packet.fds[0], -1);
    (void)close(pipefd[1]);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_null_start_arguments);
    NX_RUN(nx_test_null_manager_closes_packet);
    NX_TEST_END();
}
