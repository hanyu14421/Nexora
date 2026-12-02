/* s6-fdholder-compatible fd store: cross-process store/retrieve/list/delete.
 *
 * Wire subset of the s6-fdholder protocol: six-byte frame header
 * (uint32 payload length, uint16 fd count, big endian), then one command
 * byte. Payload layouts follow s6-fdholderd:
 *   S <12-byte tain deadline> <idlen> <id> NUL     store one fd
 *   R <delete?> <idlen> <id> NUL                  retrieve one fd
 *   D <idlen> <id> NUL                            delete
 *   L                                             list (empty payload)
 *   ?                                             getdump (empty payload)
 *   ! <uint32 count>                               setdump start
 *   . <entry>...                                  setdump data (multi-fd)
 * Entries are <12-byte tain deadline><idlen><id>. Replies are one errno byte;
 * retrieve success carries the fd, list carries <zero byte><uint32 count>
 * <NUL-terminated ids>, getdump carries a 9-byte count header followed by
 * data frames, setdump carries a 5-byte chunk header.
 *
 * A daemon started with a rules directory or a CDB rules file implements the
 * s6 uid/gid access-rules subset (allow/deny plus STORE/RETRIEVE regex, LIST,
 * GETDUMP, SETDUMP) using SO_PEERCRED. Without one it stays local-only behind
 * Unix socket permissions.
 */
#ifndef NEXORA_ACTIVATION_FDHOLDER_H
#define NEXORA_ACTIVATION_FDHOLDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_FDHOLDER_MAX 16
#define NX_FDHOLDER_ID_MAX 96
#define NX_FDHOLDER_PATH_MAX 256

typedef struct {
    bool used;
    /* Fresh on every FREE->STORED transition (including replace). Kept across
     * lease rollback and never zero, so a reused slot has a new identity. */
    uint64_t generation;
    char id[NX_FDHOLDER_ID_MAX];
    int fd;
    uint64_t expires_ms; /* 0 = never */
    /* Consume-with-ACK lease: the entry stays owned by the holder until the
     * client confirms receipt (or the lease expires and it becomes visible
     * again). Leased entries are never listed or exported to other clients. */
    bool leased;
    uint32_t lease_token;
    uint64_t lease_ms; /* absolute monotonic deadline of the lease */
} nx_fdholder_entry;

typedef struct {
    int listen_fd;
    /* Trusted parent directory FD: every identity check and unlink uses this
     * dirfd plus the basename, never a re-resolved absolute path. */
    int dir_fd;
    char path[NX_FDHOLDER_PATH_MAX];
    /* Authoritative basename under dir_fd; never re-derived from path at
     * cleanup time (bare relative paths have no '/'). */
    char base[NX_FDHOLDER_PATH_MAX];
    bool unlink_on_close;
    /* dev/ino of the socket node created by the successful bind; cleanup only
     * unlinks the pathname while it still refers to this identity. */
    bool path_identity_valid;
    dev_t path_dev;
    ino_t path_ino;
    bool rules_enabled;
    char rules_path[NX_FDHOLDER_PATH_MAX];
    nx_fdholder_entry entries[NX_FDHOLDER_MAX];
    uint32_t lease_seq; /* never wraps: exhaustion fails closed */
    uint64_t entry_generation;
    /* Test seam: NULL uses CLOCK_MONOTONIC. Never set by production code. */
    uint64_t (*clock_ms)(void);
    char last_error[160];
} nx_fdholder;

void nx_fdholder_init(nx_fdholder *holder);
/* Bind and listen on a Unix socket; path is unlinked on close only when this
 * process created it. */
nx_error nx_fdholder_open(nx_fdholder *holder, const char *path);
/* Same, with s6 access rules. rules may be a rules directory (-i) or a CDB
 * rules file (-x); it must exist. NULL keeps the permissive local-only mode. */
nx_error nx_fdholder_open_rules(nx_fdholder *holder, const char *path, const char *rules);
/* Graceful shutdown: stop accepting new clients and remove the owned socket
 * path, but keep stored descriptors and in-flight leases servable through
 * already accepted connections. Idempotent. */
nx_error nx_fdholder_drain(nx_fdholder *holder);
/* True once the listener is drained and no unacknowledged lease remains.
 * Expires due leases before answering. */
bool nx_fdholder_drained(nx_fdholder *holder);
void nx_fdholder_close(nx_fdholder *holder);

/* Accept and serve at most one request. timeout_ms=0 polls once. served is
 * true when a connection was handled. */
nx_error nx_fdholder_step(nx_fdholder *holder, unsigned timeout_ms, bool *served);

/* Client side. store duplicates fd into the holder; retrieve returns a new
 * fd owned by the caller. delete removes an entry. list writes NUL-separated
 * ids into ids (one char[NX_FDHOLDER_ID_MAX] per entry), up to cap. */
nx_error nx_fdholder_store(const char *path, const char *id, int fd, uint64_t ttl_ms);
/* Store several descriptors in one protocol frame (s6 multi-fd S command).
 * Every id must be unique; on failure no new entry is kept. */
nx_error nx_fdholder_store_many(const char *path, const char *const ids[], const int fds[],
                                size_t count, uint64_t ttl_ms);
/* Dump the whole holder state. On success count ids/fds are returned; the
 * caller owns every fd and must close them. */
nx_error nx_fdholder_getdump(const char *path, char ids[][NX_FDHOLDER_ID_MAX], int fds[],
                             size_t cap, size_t *count);
/* Add a whole set of descriptors, replacing identifiers that already exist. */
nx_error nx_fdholder_setdump(const char *path, const char *const ids[], const int fds[],
                             size_t count);
nx_error nx_fdholder_retrieve(const char *path, const char *id, bool consume, int *out_fd);
nx_error nx_fdholder_delete(const char *path, const char *id);
nx_error nx_fdholder_list(const char *path, char ids[][NX_FDHOLDER_ID_MAX], size_t cap,
                          size_t *count);

#ifdef __cplusplus
}
#endif
#endif
