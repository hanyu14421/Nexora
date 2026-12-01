/* One activation packet model shared by socket activation, the service
 * manager and the process layer. systemd and s6 are descriptor layouts over
 * the same packet, not separate execution paths. */
#ifndef NEXORA_COMMON_ACTIVATION_H
#define NEXORA_COMMON_ACTIVATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_ACTIVATION_FD_MAX 8
#define NX_ACTIVATION_NAME_MAX 48
#define NX_ACTIVATION_SERVICE_MAX 48
#define NX_ACTIVATION_LOG_MAX 256
#define NX_ACTIVATION_PEER_MAX 64

typedef enum {
    NX_ACTIVATION_SERVICE = 0,   /* listener set handed to a long-running unit */
    NX_ACTIVATION_CONNECTION = 1 /* one accepted connection handed to a handler */
} nx_activation_kind;

typedef enum {
    NX_FD_LAYOUT_SYSTEMD = 0, /* start at fd 3 and export LISTEN_FDS */
    NX_FD_LAYOUT_S6 = 1       /* primary descriptor on fd 0, no LISTEN_* */
} nx_fd_layout;

typedef struct {
    nx_activation_kind kind;
    char service[NX_ACTIVATION_SERVICE_MAX];
    int fds[NX_ACTIVATION_FD_MAX];
    char names[NX_ACTIVATION_FD_MAX][NX_ACTIVATION_NAME_MAX];
    size_t fd_count;
    nx_fd_layout layout;
    unsigned max_handlers; /* Accept=yes concurrency limit, 0 = default */
    unsigned max_handlers_per_source; /* MaxConnectionsPerSource, 0 = unlimited */
    char peer[NX_ACTIVATION_PEER_MAX]; /* stable source identity, empty if unavailable */
    char log_dir[NX_ACTIVATION_LOG_MAX];
    /* Origin endpoint for observability. Empty for direct manager callers. */
    char socket_name[NX_ACTIVATION_NAME_MAX];
    uint64_t socket_generation;
} nx_activation_packet;

/* A resolved descriptor delivery plan: source fd -> target fd in the child,
 * plus whether the descriptor participates in LISTEN_FDS/LISTEN_FDNAMES. */
typedef struct {
    int source_fd;
    int target_fd;
    bool listen;
    char name[NX_ACTIVATION_NAME_MAX];
} nx_fd_binding;

typedef struct {
    nx_fd_binding bindings[NX_ACTIVATION_FD_MAX];
    size_t count;
    size_t listen_count;
    bool export_env;
} nx_fd_plan;

nx_fd_plan nx_fd_plan_from_packet(const nx_activation_packet *packet);
void nx_activation_packet_close(nx_activation_packet *packet);

#ifdef __cplusplus
}
#endif
#endif
