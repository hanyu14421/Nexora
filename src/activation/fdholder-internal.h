/* Internal helpers shared by the fdholder server, dump code and clients.
 * The public API lives in nexora/activation/fdholder.h. */
#ifndef NEXORA_ACTIVATION_FDHOLDER_INTERNAL_H
#define NEXORA_ACTIVATION_FDHOLDER_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nexora/activation/fdholder.h"
#include "fdholder-access.h"

#define NX_FDHOLDER_LEASE_MS 60000ULL
#define NX_FDHOLDER_WIRE_HEADER 6
#define NX_FDHOLDER_WIRE_PAYLOAD_MAX 4096
#define NX_FDHOLDER_WIRE_FDS_MAX NX_FDHOLDER_MAX

/* Six-byte s6 unixmessage header followed by payload. fds may be NULL when
 * nfds is zero; SCM_RIGHTS carries the whole array in one sendmsg. */
void nx_fdh_wire_set_deadline(uint64_t deadline_ms);
int nx_fdh_wire_send_all(int fd, const void *buf, size_t len);
int nx_fdh_frame_send(int fd, const void *payload, size_t len, const int fds[], size_t nfds);
/* Reads exactly one frame; extra descriptors beyond cap are closed. */
int nx_fdh_frame_recv(int fd, char *payload, size_t cap, size_t *len, int fds[], size_t *nfds);
/* Client getdump transaction over an already connected socket. The caller
 * owns the socket; this function never closes it. Public
 * nx_fdholder_getdump() connects, delegates and closes. */
nx_error nx_fdh_getdump_io(int sock, char ids[][NX_FDHOLDER_ID_MAX], int fds[], size_t cap,
                           size_t *count);

int nx_fdh_reply(int fd, int error);
void nx_fdh_close_fds(int fds[], size_t nfds);

/* Absolute tain deadline encoders. expires_ms is monotonic; 0 means never.
 * decode returns 1 for a valid future deadline, 0 for never, -1 for expiry.
 * A wire deadline farther than NX_FDHOLDER_TTL_MAX_MS is rejected so a wall
 * clock rollback between encode and decode cannot extend a lease arbitrarily. */
#define NX_FDHOLDER_TTL_MAX_MS (24ULL * 60ULL * 60ULL * 1000ULL)
int nx_fdh_decode_deadline(const char *p, uint64_t *expires_ms);
void nx_fdh_encode_deadline(uint64_t expires_ms, char out[12]);

nx_fdholder_entry *nx_fdh_find_entry(nx_fdholder *holder, const char *id);
/* Allocates a fresh non-zero entry generation. Never returns 0. */
uint64_t nx_fdh_next_generation(nx_fdholder *holder);
/* Adds or replaces an entry. Takes ownership of fd on success. Returns an
 * errno value or 0. The _n form takes an explicit length and rejects empty,
 * oversized, embedded-NUL, and unterminated-over-length identifiers. */
int nx_fdh_put_entry(nx_fdholder *holder, const char *id, int fd, uint64_t expires_ms,
                     bool replace);
int nx_fdh_put_entry_n(nx_fdholder *holder, const char *id, size_t id_len, int fd,
                       uint64_t expires_ms, bool replace);

/* Dump protocol handlers. Return -1 when a response was already sent,
 * otherwise an errno to reply with. */
/* RETRIEVE handler, exported so the ownership/commit behaviour is testable
 * without a live daemon. Returns -1 when a reply was already sent. */
int nx_fdh_handle_retrieve(nx_fdholder *holder, int client, const char *p, size_t len,
                           const nx_fdh_auth *auth);
/* ACK handler for consume-with-confirmation: commits only the exact lease
 * token. Unknown/expired tokens return ENOENT and change nothing. */
void nx_fdh_expire_entries(nx_fdholder *holder);
/* Deterministic TTL seam: NULL restores CLOCK_MONOTONIC. */
void nx_fdh_set_clock(nx_fdholder *holder, uint64_t (*clock_ms)(void));
int nx_fdh_handle_ack(nx_fdholder *holder, const char *p, size_t len);
int nx_fdh_handle_getdump(nx_fdholder *holder, int client, const nx_fdh_auth *auth);
int nx_fdh_handle_setdump_start(nx_fdholder *holder, int client, const nx_fdh_auth *auth,
                                const char *p, size_t len, size_t nfds, unsigned *remaining);
int nx_fdh_handle_setdump_data(nx_fdholder *holder, int client, const char *p, size_t len,
                               int fds[], size_t nfds, unsigned *remaining);
void nx_fdh_handle_setdump_command(nx_fdholder *holder, int client, const nx_fdh_auth *auth,
                                   char *payload, size_t cap, size_t len, int fds[],
                                   size_t nfds);

#endif
