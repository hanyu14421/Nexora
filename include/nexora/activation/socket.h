/* Socket activation: systemd-style .socket subset with explicit limits.
 *
 * Supported: [Unit] Description, ListenStream (TCP IPv4/IPv6 or Unix stream),
 * ListenDatagram (UDP IPv4/IPv6 or Unix datagram), Backlog, SocketMode,
 * Service=, Accept=no|yes, MaxConnections, Handoff=systemd|s6,
 * FileDescriptorName, ReusePort, KeepAlive, NoDelay, FreeBind, Broadcast,
 * BindIPv6Only.
 * A socket unit may be associated with exactly one service; several socket
 * units or listen addresses may share the same service.
 *
 * The activation module only owns listeners and produces activation
 * requests. It never spawns services: the Service Manager remains the only
 * owner of process lifecycle.
 */
#ifndef NEXORA_ACTIVATION_SOCKET_H
#define NEXORA_ACTIVATION_SOCKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "nexora/common/activation.h"
#include "nexora/common/error.h"
#include "nexora/config/unit.h"
#include "nexora/event/event.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_SOCKET_UNIT_MAX 8
#define NX_SOCKET_LISTEN_MAX 4
#define NX_SOCKET_ENDPOINT_MAX 8
#define NX_SOCKET_EXEC_MAX 4
#define NX_SOCKET_EXEC_CMD_MAX 512
#define NX_SOCKET_MAX 16
#define NX_SOCKET_NAME_MAX 48
#define NX_SOCKET_CONNECTION_MAX 8
#define NX_SOCKET_PER_SOURCE_MAX 1024
#define NX_SOCKET_TRIGGER_DEFAULT_INTERVAL_SEC 10
#define NX_SOCKET_TRIGGER_DEFAULT_BURST 200
#define NX_SOCKET_ADDR_MAX 256
#define NX_SOCKET_INDEX_NONE ((size_t)-1)

/* One endpoint's lifecycle. `armed` is an event gate on top of this state,
 * not a second lifecycle model: it only decides whether a readiness event
 * that arrives in LISTENING may produce one activation request. Path
 * ownership (owns_path/path_identity_valid) is a separate cleanup fact. */
typedef enum {
    NX_SOCKET_STATE_CONFIGURED = 0, /* unit reserved; no descriptor yet */
    NX_SOCKET_STATE_BOUND,          /* descriptor acquired, not published */
    NX_SOCKET_STATE_LISTENING,      /* bound and ready to produce requests */
    NX_SOCKET_STATE_PAUSED,         /* accept backpressure; keep kernel queue */
    NX_SOCKET_STATE_STOPPING,       /* close/unlink in progress */
    NX_SOCKET_STATE_STOPPED,        /* descriptor closed, path handled */
    NX_SOCKET_STATE_FAILED          /* unusable; close or rebuild explicitly */
} nx_socket_state;

/* One socket unit owns a set of endpoints. Every endpoint is the same
 * model regardless of where the bound descriptor comes from:
 *   BIND      - this process creates and binds the socket;
 *   FDHOLDER  - another process bound it; retrieve it by provider/id;
 *   IMPORTED  - a host injects an already-listening fd at runtime.
 * Source changes where the fd is acquired, never how readiness, handoff,
 * connection accounting or cleanup work. */
typedef enum {
    NX_SOCKET_SOURCE_BIND = 0,
    NX_SOCKET_SOURCE_FDHOLDER,
    NX_SOCKET_SOURCE_IMPORTED
} nx_socket_source;

typedef enum {
    NX_SOCKET_KIND_STREAM = 0,
    NX_SOCKET_KIND_DATAGRAM,
    NX_SOCKET_KIND_SEQPACKET,
    NX_SOCKET_KIND_FIFO,
    NX_SOCKET_KIND_NETLINK,
    NX_SOCKET_KIND_SPECIAL,
    NX_SOCKET_KIND_ANY /* resolved from the descriptor */
} nx_socket_kind;

typedef struct {
    nx_socket_source source;
    nx_socket_kind kind;
    char address[NX_SOCKET_ADDR_MAX];   /* BIND: host:port or Unix path */
    char provider[NX_SOCKET_ADDR_MAX];  /* FDHOLDER: Unix socket path */
    char provider_id[NX_SOCKET_NAME_MAX]; /* FDHOLDER: stored id */
    int netlink_family;   /* NETLINK: netlink protocol/family, e.g. NETLINK_ROUTE */
    int netlink_groups; /* NETLINK: group mask passed to bind */
} nx_socket_endpoint;

typedef enum {
    NX_SOCKET_EXEC_START_PRE = 0,
    NX_SOCKET_EXEC_START_POST,
    NX_SOCKET_EXEC_STOP_PRE,
    NX_SOCKET_EXEC_STOP_POST
} nx_socket_exec_phase;

typedef struct {
    char name[NX_SOCKET_NAME_MAX];
    char description[128];
    char service[NX_UNIT_NAME_MAX];
    /* [Unit] dependency declarations. The runtime translates these into the
     * prepared internal node it registers with the Service Manager, so a
     * .socket can participate in the same Requires/Wants/After/Before graph
     * as the service it activates. */
    char requires[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t requires_count;
    char wants[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t wants_count;
    char after[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t after_count;
    char before[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t before_count;
    char conflicts[NX_UNIT_DEPS_MAX][NX_UNIT_NAME_MAX];
    size_t conflicts_count;
    nx_socket_endpoint endpoints[NX_SOCKET_ENDPOINT_MAX];
    size_t endpoint_count;
    /* Accept=yes per-connection stdout/stderr directory. Empty inherits the
     * manager's stdio. */
    char log_dir[NX_SOCKET_ADDR_MAX];
    unsigned backlog;
    unsigned mode; /* Unix socket mode, octal value */
    bool mode_set;
    unsigned directory_mode; /* parent directory mode, octal value */
    bool directory_mode_set;
    char socket_user[32];  /* Unix socket file owner name; empty inherits */
    char socket_group[32]; /* Unix socket file group name; empty inherits */
    char bind_to_device[32]; /* SO_BINDTODEVICE interface name */
    unsigned receive_buffer; /* SO_RCVBUF, 0 = unset */
    unsigned send_buffer;    /* SO_SNDBUF, 0 = unset */
    int priority;            /* SO_PRIORITY */
    int ip_tos;              /* IP_TOS/IPV6_TCLASS */
    int ip_ttl;              /* IP_TTL/IPV6_UNICAST_HOPS */
    int mark;                /* SO_MARK */
    bool priority_set;
    bool ip_tos_set;
    bool ip_ttl_set;
    bool mark_set;
    unsigned keep_alive_time_sec;     /* TCP_KEEPIDLE, 0 = unset */
    unsigned keep_alive_interval_sec; /* TCP_KEEPINTVL, 0 = unset */
    unsigned keep_alive_count;        /* TCP_KEEPCNT, 0 = unset */
    unsigned defer_accept_sec;        /* TCP_DEFER_ACCEPT */
    bool defer_accept_set;
    bool pass_credentials; /* Unix: SO_PASSCRED */
    bool pass_security;    /* Unix/SELinux: SO_PASSSEC */
    char symlinks[4][NX_SOCKET_ADDR_MAX];
    unsigned symlink_count;
    unsigned option_mask; /* duplicate detection for option extensions */

    /* Accept=yes (systemd / s6 super-server style): accept one connection
     * per event and start a managed transient handler for it. */
    bool accept;
    nx_fd_layout layout; /* descriptor layout for Accept=yes */
    unsigned max_connections;
    unsigned max_connections_per_source; /* 0 = unlimited */
    unsigned trigger_limit_interval_sec;
    unsigned trigger_limit_burst;
    unsigned timeout_start_sec; /* ExecStartPre/ExecStartPost hook timeout */
    unsigned timeout_stop_sec;  /* ExecStopPre/ExecStopPost hook timeout */
    bool timeout_start_set;
    bool timeout_stop_set;
    char fd_name[NX_SOCKET_NAME_MAX];
    bool reuse_port;
    bool keep_alive;
    bool no_delay;
    bool free_bind;
    bool broadcast;
    int ipv6_only; /* 0 = dual stack, 1 = IPv6 only */
    char exec_commands[4][NX_SOCKET_EXEC_MAX][NX_SOCKET_EXEC_CMD_MAX];
    unsigned exec_command_count[4];
} nx_socket_unit;

typedef nx_activation_packet nx_activation_request;
typedef void (*nx_activation_event_fn)(nx_activation_request *request, nx_error error,
                                       void *user);

typedef struct {
    char name[NX_SOCKET_NAME_MAX];
    char description[128];
    char service[NX_UNIT_NAME_MAX];
    /* Stable endpoint identity. Imported endpoints use INDEX_NONE because
     * they are not part of act->units. */
    size_t unit_index;
    size_t endpoint_index;
    uint64_t generation; /* allocated by nx_socket_reserve; never zero */
    nx_socket_state state;
    char last_error[128];
    nx_socket_source source;
    nx_socket_kind kind;
    int fd;
    int original_flags;      /* F_GETFL at attach, before Accept= changes it */
    bool original_flags_valid;
    bool datagram;
    bool armed; /* a readiness event may produce the next request */
    bool accept;
    nx_fd_layout layout;
    unsigned max_connections;
    unsigned max_connections_per_source; /* 0 = unlimited */
    unsigned trigger_limit_interval_sec;
    unsigned trigger_limit_burst;
    unsigned trigger_window_start_ms;
    unsigned trigger_count;
    /* Accept=yes observability: per-endpoint delivery counters. Active count
     * is authoritative in Service Manager and queried by name/generation. */
    uint64_t connections_accepted;
    uint64_t connections_rejected;
    char last_connection_error[128];
    char pause_reason[128];
    char fd_name[NX_SOCKET_NAME_MAX];
    char log_dir[NX_SOCKET_ADDR_MAX];
    bool owns_path; /* BIND created the Unix path; unlink it on close */
    bool path_identity_valid; /* dev/ino of the node created by bind() */
    dev_t path_dev;
    ino_t path_ino;
    char unix_path[NX_SOCKET_ADDR_MAX];
    unsigned symlinks_created; /* bitmask of Symlinks= entries created */
    unsigned port; /* TCP/UDP bound port, 0 for Unix */
    /* Non-NULL only while this endpoint is registered with nx-event. */
    nx_event_source *event_source;
} nx_socket_runtime;

typedef int (*nx_activation_unlink_hook)(const char *path);

typedef struct {
    nx_socket_unit units[NX_SOCKET_UNIT_MAX];
    size_t unit_count;
    nx_socket_runtime sockets[NX_SOCKET_MAX];
    size_t socket_count;
    uint64_t socket_generation; /* last allocated endpoint generation */
    size_t poll_cursor;         /* next endpoint to inspect; round-robin */
    bool prepared;
    bool cleanup_pending; /* a previous close retained owned resources */
    char last_error[256];
    nx_activation_unlink_hook unlink_hook; /* NULL uses unlink() */
    nx_event_loop *event_loop;
    nx_activation_event_fn event_cb;
    void *event_user;
    nx_event_source *event_sources[NX_SOCKET_MAX];
} nx_activation;

/* The activation module emits the same packet the manager and process layer
 * consume. Accept=yes sets kind=CONNECTION with exactly one fd; Accept=no
 * sets kind=SERVICE with the listener set. */
void nx_activation_init(nx_activation *act);
const char *nx_activation_error(const nx_activation *act);

nx_error nx_activation_load_dir(nx_activation *act, const char *dir, nx_unit_diag *diag);
nx_error nx_socket_unit_parse_file(const char *path, nx_socket_unit *unit, nx_unit_diag *diag);

/* Bind all configured addresses and start listening. On any failure every
 * listener created by this call is closed: no partially active set is left
 * behind. */
nx_error nx_activation_prepare(nx_activation *act);

/* Transactional online reload. Parse a new .socket snapshot and reconcile it
 * with the live set:
 *   - endpoint identity is matched per listener: untouched listeners keep
 *     their descriptor and generation even when the unit adds/removes another
 *     address;
 *   - delivery-policy-only changes (Service, Accept, Backlog, connection/trigger
 *     limits, fd name, log directory, description, Exec timeouts) are applied to
 *     the retained descriptor; structural changes on a reused address fail with
 *     NX_ERR_IO ("requires restart") rather than half-applying;
 *   - added listeners are bound while the old set is still open, then old
 *     descriptors/paths are closed only after a successful commit;
 *   - any parse/bind/event-registration failure leaves the old set serving and
 *     returns the error.
 * Event-loop callbacks are re-registered against the same loop and user.
 */
nx_error nx_activation_reload(nx_activation *act, const char *dir, nx_unit_diag *diag);

/* Import an already-listening Unix/TCP/UDP socket fd. The activation module
 * takes ownership and closes it on nx_activation_close(). The fd must be a
 * bound listening socket; this is the arbitrary-fd entry point used by
 * fdholder retrieval and early-bind setups. */
nx_error nx_activation_import_fd(nx_activation *act, const nx_socket_unit *unit, int fd);

/* Retrieve and import an early-bound listener from an s6 fdholder. The holder
 * keeps its copy; this process receives an independent fd. */
nx_error nx_activation_import_from_fdholder(nx_activation *act, const nx_socket_unit *unit,
                                            const char *holder_path, const char *id);

/* Wait for a readiness event. On success `ready` is true and `req` contains
 * duplicated listener fds (ownership passes to the caller). A timeout reports
 * NX_OK with ready=false. */
nx_error nx_activation_wait(nx_activation *act, unsigned timeout_ms, nx_activation_request *req,
                            bool *ready);

/* Register every LISTENING endpoint as one nx-event IO source. The callback
 * owns the request it receives and must close it. On error request is NULL.
 * attach requires a prepared activation; detach is called by close. */
nx_error nx_activation_attach_event(nx_activation *act, nx_event_loop *loop,
                                    nx_activation_event_fn cb, void *user);
void nx_activation_detach_event(nx_activation *act);

/* Close all listener fds but keep parsed configuration for a later prepare.
 * Returns NX_ERR_IO if a close/unlink failed; the error text stays in
 * nx_activation_error(). */
nx_error nx_activation_close(nx_activation *act);

/* Allow the named service's listeners to produce a new activation request.
 * nx_activation_wait() disarms a service when it emits one request, so a
 * listener whose queued connection has not been consumed yet cannot spin the
 * caller. Call this when the service has exited (or after any state where a
 * fresh activation is meaningful), or pass NULL to rearm every service.
 * nx-activate does this automatically for stopped/failed units. */
void nx_activation_rearm(nx_activation *act, const char *service);

/* Accept=yes backpressure: while full is true the named listener is left in
 * the kernel queue and nx_activation_wait() will not accept from it. Clear it
 * when a managed handler exits. This compatibility entry point applies to
 * every endpoint with that socket name. */
void nx_activation_set_backpressure(nx_activation *act, const char *socket_name, bool full);

/* Per-endpoint backpressure. Service Manager instance counts remain the
 * authority; activation does not keep a second handler ledger. generation is
 * checked so a stale caller cannot pause a reused slot. Returns NX_OK on a
 * valid transition or idempotent request, NX_ERR_INVALID_ARGUMENT for a bad
 * index, NX_ERR_CONFLICT for a stale generation or non-live endpoint. */
nx_error nx_activation_set_backpressure_endpoint(nx_activation *act, size_t socket_index,
                                                 uint64_t generation, bool full);

/* Record the manager's verdict for one accepted connection. Accepted increments
 * the endpoint's delivery count; rejected increments the rejection count and
 * stores the reason. A stale generation is ignored after reload. */
void nx_activation_note_connection_result(nx_activation *act, const char *socket_name,
                                          uint64_t generation, bool accepted,
                                          const char *reason);

unsigned nx_activation_bound_port(const nx_activation *act, const char *socket_name);
const nx_socket_runtime *nx_activation_find(const nx_activation *act, const char *socket_name);
const char *nx_socket_state_name(nx_socket_state state);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ACTIVATION_SOCKET_H */
