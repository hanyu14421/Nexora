#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "nexora/common/activation.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void fill_packet(nx_activation_packet *pkt, nx_activation_kind kind,
                        nx_fd_layout layout, size_t count)
{
    size_t i;

    memset(pkt, 0, sizeof(*pkt));
    pkt->kind = kind;
    pkt->layout = layout;
    pkt->fd_count = count;
    (void)snprintf(pkt->service, sizeof(pkt->service), "demo.service");
    for (i = 0; i < count; i++) {
        pkt->fds[i] = (int)(10 + i);
        (void)snprintf(pkt->names[i], sizeof(pkt->names[i]), "fd%zu", i);
    }
}

static void nx_test_service_plan(void)
{
    nx_activation_packet pkt;
    nx_fd_plan plan;
    size_t i;

    fill_packet(&pkt, NX_ACTIVATION_SERVICE, NX_FD_LAYOUT_SYSTEMD, 3);
    plan = nx_fd_plan_from_packet(&pkt);
    NX_CHECK_INT(plan.count, 3);
    NX_CHECK_INT(plan.listen_count, 3);
    NX_CHECK(plan.export_env);
    for (i = 0; i < plan.count; i++) {
        NX_CHECK_INT(plan.bindings[i].source_fd, (int)(10 + i));
        NX_CHECK_INT(plan.bindings[i].target_fd, (int)(3 + i));
        NX_CHECK(plan.bindings[i].listen);
        NX_CHECK_STR(plan.bindings[i].name, pkt.names[i]);
    }
}

static void nx_test_connection_layouts(void)
{
    nx_activation_packet pkt;
    nx_fd_plan plan;

    fill_packet(&pkt, NX_ACTIVATION_CONNECTION, NX_FD_LAYOUT_SYSTEMD, 1);
    plan = nx_fd_plan_from_packet(&pkt);
    NX_CHECK_INT(plan.count, 1);
    NX_CHECK_INT(plan.listen_count, 1);
    NX_CHECK(plan.export_env);
    NX_CHECK_INT(plan.bindings[0].target_fd, 3);
    NX_CHECK(plan.bindings[0].listen);

    fill_packet(&pkt, NX_ACTIVATION_CONNECTION, NX_FD_LAYOUT_S6, 1);
    plan = nx_fd_plan_from_packet(&pkt);
    NX_CHECK_INT(plan.count, 1);
    NX_CHECK_INT(plan.listen_count, 0);
    NX_CHECK(!plan.export_env);
    NX_CHECK_INT(plan.bindings[0].target_fd, 0);
    NX_CHECK(!plan.bindings[0].listen);
}

static void nx_test_empty_and_close(void)
{
    nx_activation_packet pkt;
    nx_fd_plan plan;
    int fds[2] = {-1, -1};

    fill_packet(&pkt, NX_ACTIVATION_SERVICE, NX_FD_LAYOUT_SYSTEMD, 0);
    plan = nx_fd_plan_from_packet(&pkt);
    NX_CHECK_INT(plan.count, 0);
    NX_CHECK_INT(plan.listen_count, 0);
    NX_CHECK(!plan.export_env);

    NX_REQUIRE_INT(pipe(fds), 0);
    fill_packet(&pkt, NX_ACTIVATION_SERVICE, NX_FD_LAYOUT_SYSTEMD, 2);
    pkt.fds[0] = fds[0];
    pkt.fds[1] = fds[1];
    nx_activation_packet_close(&pkt);
    NX_CHECK_INT(pkt.fd_count, 0);
    NX_CHECK_INT(pkt.fds[0], -1);
    NX_CHECK_INT(pkt.fds[1], -1);
    NX_CHECK(fcntl(fds[0], F_GETFD) < 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_service_plan);
    NX_RUN(nx_test_connection_layouts);
    NX_RUN(nx_test_empty_and_close);
    NX_TEST_END();
}
