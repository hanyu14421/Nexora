/* Control-plane Unix socket. IPC submits requests; it never changes lifecycle
 * state or signals a process itself. Every mutating command goes through the
 * Service Manager, and every response carries a Request ID.
 *
 * Protocol (NXIPC/1, line-oriented UTF-8/ASCII):
 *   hello
 *   list
 *   status <unit>
 *   start|stop|restart|reload <unit>
 *   reload-sockets
 *   subscribe [since=<seq>]
 *   unsubscribe
 *   shutdown [poweroff|reboot|halt]
 *   recovery
 *   ping
 *   quit
 *
 * Responses are one line: OK ... | ERR ... ; request id is always present.
 * Subscribed clients receive EVENT lines. A slow subscriber is buffered up to
 * NX_IPC_OUT_MAX; when full events are dropped and counted, never allowed to
 * block the runtime loop.
 */
#ifndef NEXORA_RUNTIME_IPC_H
#define NEXORA_RUNTIME_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "nexora/activation/socket.h"
#include "nexora/common/error.h"
#include "nexora/service/event.h"
#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_IPC_PROTO "NXIPC/1"
#define NX_IPC_VERSION 1
#define NX_IPC_MAX_CLIENTS 8
#define NX_IPC_LINE_MAX 512
#define NX_IPC_OUT_MAX 8192
#define NX_IPC_PATH_MAX 108

/* Test seam: return 0 and fill uid/pid only when credentials were read
 * successfully. Any other result is treated as an unverifiable peer. */
typedef int (*nx_ipc_peercred_reader)(int fd, uid_t *uid, pid_t *pid);

typedef struct {
    bool active;
    int fd;
    uid_t uid;
    pid_t pid;
    bool subscribed;
    uint64_t last_seq;
    char in[NX_IPC_LINE_MAX];
    size_t in_len;
    char out[NX_IPC_OUT_MAX];
    size_t out_len;
    bool overrun;
    bool close_after_flush;
    uint64_t dropped_events;
} nx_ipc_client;

typedef int (*nx_ipc_unlink_hook)(const char *path);

/* The runtime owns the actual stop; IPC only records the request. */
typedef nx_error (*nx_ipc_shutdown_request)(const char *action, void *ctx);
typedef nx_error (*nx_ipc_recovery_request)(const char *reason, void *ctx);
/* Reload the .socket snapshot without touching service lifecycle. NULL
 * rejects the reload-sockets command. */
typedef nx_error (*nx_ipc_reload_sockets_request)(void *ctx);

typedef struct {
    int fd;
    char path[NX_IPC_PATH_MAX];
    bool started;     /* listener is active; poll may use it */
    bool path_owned;  /* the pathname still needs to be unlinked */
    bool path_identity_valid; /* bind() succeeded; dev/ino identify our node */
    dev_t path_dev;
    ino_t path_ino;
    nx_manager *manager;
    nx_activation *activation;
    nx_timers *timers;
    nx_event_bus *events;
    nx_ipc_peercred_reader peercred_reader; /* NULL uses SO_PEERCRED */
    nx_ipc_unlink_hook unlink_hook;         /* NULL uses unlink() */
    nx_ipc_shutdown_request shutdown_request; /* NULL rejects shutdown */
    void *shutdown_ctx;
    nx_ipc_recovery_request recovery_request; /* NULL rejects recovery */
    void *recovery_ctx;
    nx_ipc_reload_sockets_request reload_sockets_request; /* NULL rejects */
    void *reload_sockets_ctx;
    nx_ipc_client clients[NX_IPC_MAX_CLIENTS];
    unsigned accepted;
    unsigned rejected;
    unsigned dropped_events;
    char last_error[256];
} nx_ipc_server;

void nx_ipc_init(nx_ipc_server *ipc);
nx_error nx_ipc_start(nx_ipc_server *ipc, const char *path, nx_manager *manager,
                      nx_activation *activation, nx_timers *timers, nx_event_bus *events);
nx_error nx_ipc_close(nx_ipc_server *ipc);
unsigned nx_ipc_poll(nx_ipc_server *ipc, unsigned timeout_ms);
const char *nx_ipc_error(const nx_ipc_server *ipc);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_RUNTIME_IPC_H */
