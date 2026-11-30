#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"

#ifndef NX_TEMPLATE_HELPER
#define NX_TEMPLATE_HELPER "build/tests/nx_test_template_service"
#endif

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }
    if (fputs(text, f) == EOF) {
        (void)fclose(f);
        return -1;
    }
    return fclose(f);
}

static void sleep_ms(unsigned ms)
{
    struct timespec ts = {0, (long)ms * 1000 * 1000};
    (void)nanosleep(&ts, NULL);
}

int main(void)
{
    nx_manager_init(&mgr);
    char root[] = "/tmp/nx-handler-dep-XXXXXX";
    char units[300];
    char logs[300];
    char file[400];
    char text[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_activation_packet pkt;
    int sv[2];
    size_t i;

    if (mkdtemp(root) == NULL) {
        return 1;
    }
    (void)snprintf(units, sizeof(units), "%s/units", root);
    (void)snprintf(logs, sizeof(logs), "%s/logs", root);
    if (mkdir(units, 0700) != 0 || mkdir(logs, 0700) != 0) {
        return 1;
    }
    (void)snprintf(file, sizeof(file), "%s/dep3.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=/bin/sh -c 'sleep 1; exit 1'\nRestart=no\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n");
    if (write_file(file, text) != 0) return 1;
    (void)snprintf(file, sizeof(file), "%s/wait3@.service", units);
    (void)snprintf(text, sizeof(text),
                   "[Unit]\nRequires=dep3\n[Service]\nExecStart=%s %%i\n"
                   "Restart=always\nRestartSec=2\nTimeoutStartSec=2\nTimeoutStopSec=2\n",
                   NX_TEMPLATE_HELPER);
    if (write_file(file, text) != 0) return 1;
    NX_CHECK_INT(nx_manager_load_dir(&mgr, units, &diag), NX_OK);
    NX_REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    (void)setenv("NX_CONN_EXIT", "1", 1);
    memset(&pkt, 0, sizeof(pkt));
    pkt.kind = NX_ACTIVATION_CONNECTION;
    pkt.layout = NX_FD_LAYOUT_SYSTEMD;
    pkt.max_handlers = 4;
    pkt.fds[0] = sv[0];
    pkt.fd_count = 1;
    (void)snprintf(pkt.service, sizeof(pkt.service), "wait3@");
    (void)snprintf(pkt.names[0], sizeof(pkt.names[0]), "w3");
    (void)snprintf(pkt.log_dir, sizeof(pkt.log_dir), "%.255s", logs);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &pkt), NX_OK);
    for (i = 0; i < 400; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_manager_state(&mgr, "dep3") == NX_SERVICE_FAILED &&
            nx_manager_instance_count(&mgr) == 1) {
            break;
        }
        sleep_ms(10);
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "dep3"), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 1);
    for (i = 0; i < 800; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_manager_instance_count(&mgr) == 0) {
            break;
        }
        sleep_ms(10);
    }
    (void)unsetenv("NX_CONN_EXIT");
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 0);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "required service 'dep3' is failed") != NULL);
    close(sv[1]);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    NX_TEST_END();
}
