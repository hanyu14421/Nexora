#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

uint64_t nx_fdh_next_generation(nx_fdholder *holder)
{
    holder->entry_generation++;
    if (holder->entry_generation == 0) {
        holder->entry_generation = 1; /* 0 is "no entry" */
    }
    return holder->entry_generation;
}

static nx_fdholder_entry *free_entry(nx_fdholder *holder)
{
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (!holder->entries[i].used) {
            return &holder->entries[i];
        }
    }
    return NULL;
}

static nx_fdholder_entry *find_entry_n(nx_fdholder *holder, const char *id, size_t id_len)
{
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        nx_fdholder_entry *e = &holder->entries[i];
        if (e->used && strlen(e->id) == id_len && memcmp(e->id, id, id_len) == 0) {
            return e;
        }
    }
    return NULL;
}

int nx_fdh_put_entry_n(nx_fdholder *holder, const char *id, size_t id_len, int fd,
                       uint64_t expires_ms, bool replace)
{
    nx_fdholder_entry *e;

    if (holder == NULL || id == NULL || id_len == 0 || id_len >= NX_FDHOLDER_ID_MAX ||
        memchr(id, '\0', id_len) != NULL) {
        return EINVAL;
    }
    e = find_entry_n(holder, id, id_len);
    if (e != NULL) {
        if (!replace || e->leased) {
            return EBUSY; /* leased: pending client confirmation owns it */
        }
        close(e->fd);
        memset(e, 0, sizeof(*e));
    } else {
        e = free_entry(holder);
        if (e == NULL) {
            return ENFILE;
        }
    }
    e->used = true;
    e->generation = nx_fdh_next_generation(holder);
    e->fd = fd;
    e->expires_ms = expires_ms;
    memcpy(e->id, id, id_len);
    e->id[id_len] = '\0';
    return 0;
}

int nx_fdh_put_entry(nx_fdholder *holder, const char *id, int fd, uint64_t expires_ms,
                     bool replace)
{
    size_t id_len;

    if (id == NULL) {
        return EINVAL;
    }
    /* Bound the read so a caller-supplied non-terminated buffer cannot make
     * this helper walk past NX_FDHOLDER_ID_MAX or be silently truncated. */
    id_len = strnlen(id, NX_FDHOLDER_ID_MAX);
    if (id_len == NX_FDHOLDER_ID_MAX) {
        return EINVAL;
    }
    return nx_fdh_put_entry_n(holder, id, id_len, fd, expires_ms, replace);
}
