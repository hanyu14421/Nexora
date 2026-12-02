#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/event/event.h"
#include "nexora/service/manager.h"
#include "nexora/service/state.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define NX_SYSTEM_FUZZ_MAX_INPUT 4096u
#define NX_SYSTEM_FUZZ_MAX_OPS 64u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_manager *manager;
    nx_activation *activation;
    unsigned fired;
    bool failed;
} system_event_context;

static void fail(void)
{
    __builtin_trap();
}

static void cleanup_fixture(const char *root);

static bool write_unit(const char *root, const char *name, const char *body)
{
    char path[320];
    int fd;
    size_t len = strlen(body);
    ssize_t written;

    if (snprintf(path, sizeof(path), "%s/%s", root, name) >= (int)sizeof(path)) {
        return false;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    written = write(fd, body, len);
    (void)close(fd);
    if (written != (ssize_t)len) {
        (void)unlink(path);
        return false;
    }
    return true;
}

static void system_socket_event(nx_activation_packet *request, nx_error error,
                                void *user)
{
    system_event_context *ctx = user;

    if (ctx == NULL || ctx->manager == NULL || ctx->failed) {
        if (request != NULL) {
            nx_activation_packet_close(request);
        }
        return;
    }
    if (error != NX_OK || request == NULL) {
        ctx->failed = true;
        if (request != NULL) {
            nx_activation_packet_close(request);
        }
        return;
    }
    if (nx_manager_start_activation(ctx->manager, request) != NX_OK) {
        /* Ownership is consumed by the activation entry point on every path. */
        ctx->failed = true;
        return;
    }
    ctx->fired++;
    nx_activation_rearm(ctx->activation, "fuzz-system");
}

static int connect_unix(const char *path)
{
    struct sockaddr_un address;
    int fd;

    if (strlen(path) >= sizeof(address.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, path);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool make_fixture(char root[256])
{
    char templ[] = "/tmp/nx-system-fuzz-XXXXXX";
    char *dir;
    static const char service[] =
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=/bin/sleep 30\n"
        "TimeoutStopSec=1\n"
        "Restart=no\n";

    dir = mkdtemp(templ);
    if (dir == NULL) {
        return false;
    }
    if (strlen(dir) >= 256u) {
        (void)rmdir(dir);
        return false;
    }
    strcpy(root, dir);
    if (!write_unit(root, "a.service", service)) {
        (void)rmdir(root);
        return false;
    }
    if (!write_unit(root, "b.service",
                    "[Unit]\nRequires=a.service\nAfter=a.service\n"
                    "[Service]\nType=simple\n"
                    "ExecStart=/bin/sleep 30\n"
                    "TimeoutStopSec=1\nRestart=no\n")) {
        cleanup_fixture(root);
        return false;
    }
    if (!write_unit(root, "fuzz-system.service", service)) {
        cleanup_fixture(root);
        return false;
    }
    {
        char socket_body[768];
        if (snprintf(socket_body, sizeof(socket_body),
                     "[Socket]\nListenStream=%s/fuzz.sock\n"
                     "Service=fuzz-system\nAccept=no\n", root) >=
            (int)sizeof(socket_body) ||
            !write_unit(root, "fuzz-system.socket", socket_body)) {
            cleanup_fixture(root);
            return false;
        }
    }
    return true;
}

static void cleanup_fixture(const char *root)
{
    char path[320];

    if (snprintf(path, sizeof(path), "%s/a.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/b.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz-system.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/fuzz-system.socket", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    (void)rmdir(root);
}

static void check_query_is_pure(nx_manager *mgr)
{
    nx_service_state before_a = nx_manager_state(mgr, "a");
    nx_service_state before_b = nx_manager_state(mgr, "b");
    nx_service_state after_a = nx_manager_state(mgr, "a");
    nx_service_state after_b = nx_manager_state(mgr, "b");

    if (before_a != after_a || before_b != after_b) {
        fail();
    }
}

static void check_requires(nx_manager *mgr)
{
    nx_service_state a = nx_manager_state(mgr, "a");
    nx_service_state b = nx_manager_state(mgr, "b");

    if (b == NX_SERVICE_RUNNING && a != NX_SERVICE_RUNNING) {
        fail();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char root[256];
    char socket_path[320];
    nx_manager mgr;
    nx_activation act;
    nx_event_loop *loop = NULL;
    system_event_context event_context;
    nx_unit_diag diag;
    bool manager_loaded = false;
    bool activation_ready = false;
    size_t i;
    size_t ops;

    if (data == NULL || size > NX_SYSTEM_FUZZ_MAX_INPUT) {
        return 0;
    }
    if (!make_fixture(root)) {
        return 0;
    }

    nx_manager_init(&mgr);
    if (nx_manager_load_dir(&mgr, root, &diag) != NX_OK) {
        cleanup_fixture(root);
        return 0;
    }
    manager_loaded = true;

    if (snprintf(socket_path, sizeof(socket_path), "%s/fuzz.sock", root) >=
        (int)sizeof(socket_path)) {
        fail();
    }
    nx_activation_init(&act);
    if (nx_activation_load_dir(&act, root, &diag) != NX_OK ||
        nx_activation_prepare(&act) != NX_OK) {
        (void)nx_activation_close(&act);
        (void)nx_manager_shutdown(&mgr);
        cleanup_fixture(root);
        return 0;
    }
    activation_ready = true;
    loop = nx_event_new();
    if (loop == NULL) {
        fail();
    }
    memset(&event_context, 0, sizeof(event_context));
    event_context.manager = &mgr;
    event_context.activation = &act;
    if (nx_activation_attach_event(&act, loop, system_socket_event,
                                   &event_context) != NX_OK) {
        fail();
    }

    ops = size < NX_SYSTEM_FUZZ_MAX_OPS ? size : NX_SYSTEM_FUZZ_MAX_OPS;
    for (i = 0; i < ops; i++) {
        unsigned op = data[i] % 8u;

        switch (op) {
        case 0:
            if (nx_manager_start(&mgr, "a") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_RUNNING) {
                    fail();
                }
            }
            break;
        case 1:
            if (nx_manager_stop(&mgr, "a") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_STOPPED ||
                    nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
                    fail();
                }
            }
            break;
        case 2:
            if (nx_manager_start(&mgr, "b") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_RUNNING ||
                    nx_manager_state(&mgr, "b") != NX_SERVICE_RUNNING) {
                    fail();
                }
            }
            break;
        case 3:
            if (nx_manager_stop(&mgr, "b") == NX_OK) {
                if (nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
                    fail();
                }
            }
            break;
        case 4:
            (void)nx_manager_poll(&mgr, 0);
            break;
        case 5:
            check_query_is_pure(&mgr);
            break;
        case 6:
            check_requires(&mgr);
            break;
        case 7:
            if (event_context.fired == 0u && !event_context.failed) {
                int client = connect_unix(socket_path);
                if (client >= 0) {
                    (void)close(client);
                    (void)nx_event_run(loop, 100);
                    if (event_context.failed || event_context.fired != 1u ||
                        nx_manager_state(&mgr, "fuzz-system") !=
                            NX_SERVICE_RUNNING) {
                        fail();
                    }
                }
            }
            break;
        default:
            break;
        }
    }

    if (activation_ready) {
        nx_activation_detach_event(&act);
        (void)nx_activation_close(&act);
        activation_ready = false;
    }
    if (loop != NULL) {
        nx_event_free(loop);
        loop = NULL;
    }
    if (manager_loaded) {
        if (nx_manager_shutdown(&mgr) != NX_OK) {
            fail();
        }
        manager_loaded = false;
    }
    if (nx_manager_state(&mgr, "a") != NX_SERVICE_STOPPED ||
        nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED ||
        nx_manager_state(&mgr, "fuzz-system") != NX_SERVICE_STOPPED) {
        fail();
    }
    cleanup_fixture(root);
    return 0;
}
