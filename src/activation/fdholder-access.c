/* s6 access-rules subset for the fdholder: uid/gid key checks, allow/deny
 * files or CDB records and the S6_FDHOLDER_* environment rights. */
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "fdholder-access.h"

#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define NX_RULE_PATH_MAX 512
#define NX_RULE_LINE_MAX 512
#define NX_RULE_CDB_MAX ((size_t)1024u * 1024u)

static bool is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool read_first_line(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t n;
    if (f == NULL) {
        return false;
    }
    if (fgets(out, (int)cap, f) == NULL) {
        (void)fclose(f);
        return false;
    }
    (void)fclose(f);
    n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) {
        out[--n] = '\0';
    }
    return n > 0;
}

static bool rule_leaf(char *out, size_t cap, const char *dir, const char *leaf)
{
    int n = snprintf(out, cap, "%s/%s", dir, leaf);
    return n > 0 && (size_t)n < cap;
}

static bool rule_key(char *out, size_t cap, const char *rules, const char *key)
{
    int n = snprintf(out, cap, "%s/%s", rules, key);
    return n > 0 && (size_t)n < cap;
}

static bool env_file(char *out, size_t cap, const char *dir, const char *name)
{
    int n = snprintf(out, cap, "%s/env/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

static void set_regex(nx_fdh_auth *auth, const char *value, size_t len, bool write)
{
    regex_t *re = write ? &auth->wre : &auth->rre;
    bool *has = write ? &auth->has_wre : &auth->has_rre;
    char *copy;
    int n;

    if (len == 0) {
        return;
    }
    while (len > 0 && (value[len - 1] == '\n' || value[len - 1] == '\r')) {
        len--;
    }
    if (len == 0) {
        return;
    }
    copy = malloc(len + 1);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, value, len);
    copy[len] = '\0';
    n = regcomp(re, copy, REG_EXTENDED | REG_NOSUB);
    free(copy);
    if (n == 0) {
        *has = true;
    }
}

static void compile_regex(const char *dir, const char *name, nx_fdh_auth *auth, bool write)
{
    char path[NX_RULE_PATH_MAX];
    char line[NX_RULE_LINE_MAX];
    if (!env_file(path, sizeof(path), dir, name) ||
        !read_first_line(path, line, sizeof(line))) {
        return;
    }
    set_regex(auth, line, strlen(line), write);
}

static void load_fs_rights(nx_fdh_auth *auth, const char *rule_dir_path)
{
    char path[NX_RULE_PATH_MAX];
    auth->allowed = true;
    auth->can_list = env_file(path, sizeof(path), rule_dir_path, "S6_FDHOLDER_LIST") &&
                     is_file(path);
    auth->can_getdump = env_file(path, sizeof(path), rule_dir_path, "S6_FDHOLDER_GETDUMP") &&
                        is_file(path);
    auth->can_setdump = env_file(path, sizeof(path), rule_dir_path, "S6_FDHOLDER_SETDUMP") &&
                        is_file(path);
    compile_regex(rule_dir_path, "S6_FDHOLDER_RETRIEVE_REGEX", auth, false);
    compile_regex(rule_dir_path, "S6_FDHOLDER_STORE_REGEX", auth, true);
}

static int check_fs_key(void *ctx, const char *key, nx_fdh_auth *auth, bool *matched)
{
    const char *rules = ctx;
    char dir[NX_RULE_PATH_MAX];
    char leaf[NX_RULE_PATH_MAX];
    *matched = false;
    if (!rule_key(dir, sizeof(dir), rules, key)) {
        return 0;
    }
    if (rule_leaf(leaf, sizeof(leaf), dir, "allow") && is_file(leaf)) {
        load_fs_rights(auth, dir);
        *matched = true;
    } else if (rule_leaf(leaf, sizeof(leaf), dir, "deny") && is_file(leaf)) {
        auth->allowed = false;
        *matched = true;
    }
    return 0;
}

/* ---- CDB backend ------------------------------------------------------- */

typedef struct {
    const unsigned char *data;
    size_t size;
} nx_cdb_view;

static uint32_t read_u32le(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t read_u16be(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t cdb_hash(const char *key)
{
    uint32_t h = 5381;
    while (*key != '\0') {
        h = (h * 33u) ^ (unsigned char)*key++;
    }
    return h;
}

static bool cdb_record(const nx_cdb_view *db, uint32_t pos, const char *key,
                       const unsigned char **value, size_t *len)
{
    uint32_t klen;
    uint32_t dlen;
    if (pos == 0 || (size_t)pos + 8 > db->size) {
        return false;
    }
    klen = read_u32le(db->data + pos);
    dlen = read_u32le(db->data + pos + 4);
    if (klen > db->size - pos - 8 || dlen > db->size - pos - 8 - klen) {
        return false;
    }
    if ((size_t)klen != strlen(key) ||
        memcmp(db->data + pos + 8, key, klen) != 0) {
        return false;
    }
    *value = db->data + pos + 8 + klen;
    *len = dlen;
    return true;
}

static int cdb_lookup(const nx_cdb_view *db, const char *key, const unsigned char **value,
                      size_t *len)
{
    uint32_t hash;
    uint32_t table;
    uint32_t slots;
    uint32_t start;
    uint32_t i;

    if (db->size < 2048) {
        return -1;
    }
    hash = cdb_hash(key);
    table = read_u32le(db->data + (size_t)(hash & 255u) * 8u);
    slots = read_u32le(db->data + (size_t)(hash & 255u) * 8u + 4u);
    if (slots == 0) {
        return 0;
    }
    if ((size_t)table > db->size || slots > (db->size - table) / 8u) {
        return -1;
    }
    start = (hash >> 8) % slots;
    for (i = 0; i < slots; i++) {
        uint32_t slot = table + (uint32_t)((size_t)(start + i) % slots) * 8u;
        uint32_t stored_hash = read_u32le(db->data + slot);
        uint32_t pos = read_u32le(db->data + slot + 4);
        if (pos == 0) {
            break;
        }
        if (stored_hash == hash && cdb_record(db, pos, key, value, len)) {
            return 1;
        }
    }
    return 0;
}

static void apply_env(nx_fdh_auth *auth, const unsigned char *env, size_t len)
{
    size_t i = 0;
    while (i < len) {
        size_t end = i;
        size_t eq = 0;
        bool has_eq = false;
        while (end < len && env[end] != '\0') {
            if (env[end] == '=' && !has_eq) {
                eq = end;
                has_eq = true;
            }
            end++;
        }
        if (has_eq) {
            size_t name_len = eq - i;
            const char *value = (const char *)env + eq + 1;
            size_t value_len = end - eq - 1;
            if (name_len == sizeof("S6_FDHOLDER_LIST") - 1 &&
                memcmp(env + i, "S6_FDHOLDER_LIST", sizeof("S6_FDHOLDER_LIST") - 1) == 0) {
                auth->can_list = true;
            } else if (name_len == sizeof("S6_FDHOLDER_GETDUMP") - 1 &&
                memcmp(env + i, "S6_FDHOLDER_GETDUMP", sizeof("S6_FDHOLDER_GETDUMP") - 1) == 0) {
                auth->can_getdump = true;
            } else if (name_len == sizeof("S6_FDHOLDER_SETDUMP") - 1 &&
                memcmp(env + i, "S6_FDHOLDER_SETDUMP", sizeof("S6_FDHOLDER_SETDUMP") - 1) == 0) {
                auth->can_setdump = true;
            } else if (name_len == sizeof("S6_FDHOLDER_STORE_REGEX") - 1 &&
                memcmp(env + i, "S6_FDHOLDER_STORE_REGEX",
                       sizeof("S6_FDHOLDER_STORE_REGEX") - 1) == 0) {
                set_regex(auth, value, value_len, true);
            } else if (name_len == sizeof("S6_FDHOLDER_RETRIEVE_REGEX") - 1 &&
                memcmp(env + i, "S6_FDHOLDER_RETRIEVE_REGEX", sizeof("S6_FDHOLDER_RETRIEVE_REGEX") - 1) == 0) {
                set_regex(auth, value, value_len, false);
            }
        }
        i = end + 1;
    }
}

static int cdb_rights(nx_fdh_auth *auth, const unsigned char *value, size_t len)
{
    uint16_t envlen;
    uint16_t execlen;

    if (len == 0) {
        return -1;
    }
    if (value[0] == 'D') {
        auth->allowed = false;
        return 1;
    }
    if (value[0] != 'A') {
        return 0;
    }
    if (len < 5 || len > 8197) {
        return -1;
    }
    envlen = read_u16be(value + 1);
    if (envlen > 4096 || len - 5 < envlen) {
        return -1;
    }
    execlen = read_u16be(value + 3 + envlen);
    if (execlen > 4096 || 5u + envlen + execlen != len) {
        return -1;
    }
    auth->allowed = true;
    apply_env(auth, value + 3, envlen);
    return 1;
}

static int check_cdb_key(void *ctx, const char *key, nx_fdh_auth *auth, bool *matched)
{
    const nx_cdb_view *db = ctx;
    const unsigned char *value = NULL;
    size_t len = 0;
    int found;

    *matched = false;
    found = cdb_lookup(db, key, &value, &len);
    if (found <= 0) {
        return found;
    }
    found = cdb_rights(auth, value, len);
    if (found < 0) {
        return -1;
    }
    *matched = found == 1;
    return 0;
}

typedef int (*rule_check)(void *, const char *, nx_fdh_auth *, bool *);

/* s6 uidgid order: uid/self, uid/<uid>, gid/self, gid/<gid>, uid/default.
 * "self" entries only participate for the daemon's own effective ids. */
static int lookup_rules(void *ctx, rule_check check, uid_t uid, gid_t gid, nx_fdh_auth *auth)
{
    char uidbuf[32];
    char gidbuf[32];
    char key[64];
    bool matched = false;

    (void)snprintf(uidbuf, sizeof(uidbuf), "%lu", (unsigned long)uid);
    (void)snprintf(gidbuf, sizeof(gidbuf), "%lu", (unsigned long)gid);
    if (uid == geteuid()) {
        if (check(ctx, "uid/self", auth, &matched) != 0) {
            return -1;
        }
        if (matched) {
            return 0;
        }
    }
    (void)snprintf(key, sizeof(key), "uid/%s", uidbuf);
    if (check(ctx, key, auth, &matched) != 0) {
        return -1;
    }
    if (matched) {
        return 0;
    }
    if (gid == getegid()) {
        if (check(ctx, "gid/self", auth, &matched) != 0) {
            return -1;
        }
        if (matched) {
            return 0;
        }
    }
    (void)snprintf(key, sizeof(key), "gid/%s", gidbuf);
    if (check(ctx, key, auth, &matched) != 0) {
        return -1;
    }
    if (matched) {
        return 0;
    }
    if (check(ctx, "uid/default", auth, &matched) != 0) {
        return -1;
    }
    if (!matched) {
        auth->allowed = false;
    }
    return 0;
}

static int load_cdb(const char *path, nx_cdb_view *db)
{
    struct stat st;
    unsigned char *data;
    size_t done = 0;
    int fd;

    memset(db, 0, sizeof(*db));
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 2048 ||
        (size_t)st.st_size > NX_RULE_CDB_MAX) {
        (void)close(fd);
        return -1;
    }
    data = malloc((size_t)st.st_size);
    if (data == NULL) {
        (void)close(fd);
        return -1;
    }
    while (done < (size_t)st.st_size) {
        ssize_t n = read(fd, data + done, (size_t)st.st_size - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(data);
            (void)close(fd);
            return -1;
        }
        if (n == 0) {
            break;
        }
        done += (size_t)n;
    }
    (void)close(fd);
    if (done != (size_t)st.st_size) {
        free(data);
        return -1;
    }
    db->data = data;
    db->size = done;
    return 0;
}

int nx_fdh_rules_check(const char *path)
{
    nx_cdb_view db;
    size_t i;
    if (load_cdb(path, &db) != 0) {
        return -1;
    }
    for (i = 0; i < 256; i++) {
        uint32_t table = read_u32le(db.data + i * 8u);
        uint32_t slots = read_u32le(db.data + i * 8u + 4u);
        if (slots != 0 &&
            ((size_t)table > db.size || slots > (db.size - table) / 8u)) {
            free((void *)db.data);
            return -1;
        }
    }
    free((void *)db.data);
    return 0;
}

int nx_fdh_authorize(const char *rules, int client, nx_fdh_auth *auth)
{
    struct ucred cred;
    socklen_t len = sizeof(cred);
    int result;

    memset(auth, 0, sizeof(*auth));
    if (rules == NULL) {
        auth->allowed = true;
        auth->permissive = true;
        auth->can_list = true;
        auth->can_getdump = true;
        auth->can_setdump = true;
        return 0;
    }
    if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 ||
        len != sizeof(cred)) {
        return -1;
    }
    if (is_dir(rules)) {
        return lookup_rules((void *)rules, check_fs_key, cred.uid, cred.gid, auth);
    }
    if (is_file(rules)) {
        nx_cdb_view db;
        if (load_cdb(rules, &db) != 0) {
            return -1;
        }
        result = lookup_rules(&db, check_cdb_key, cred.uid, cred.gid, auth);
        free((void *)db.data);
        return result;
    }
    return -1;
}

void nx_fdh_authorize_free(nx_fdh_auth *auth)
{
    if (auth->has_rre) {
        regfree(&auth->rre);
    }
    if (auth->has_wre) {
        regfree(&auth->wre);
    }
    memset(auth, 0, sizeof(*auth));
}

bool nx_fdh_auth_store(const nx_fdh_auth *auth, const char *id)
{
    if (auth->permissive) {
        return true;
    }
    return auth->has_wre && regexec(&auth->wre, id, 0, NULL, 0) == 0;
}

bool nx_fdh_auth_retrieve(const nx_fdh_auth *auth, const char *id)
{
    if (auth->permissive) {
        return true;
    }
    return auth->has_rre && regexec(&auth->rre, id, 0, NULL, 0) == 0;
}
