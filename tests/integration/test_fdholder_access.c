#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/fdholder.h"
#include "nexora/activation/socket.h"

#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef NX_FDHOLDER_CLI
#define NX_FDHOLDER_CLI "/nonexistent"
#endif

static pid_t serve_cli(const char *path, const char *cdb)
{
    pid_t child = fork();
    if (child == 0) {
        char cli[512];
        if (access(NX_FDHOLDER_CLI, X_OK) == 0) {
            (void)snprintf(cli, sizeof(cli), "%s", NX_FDHOLDER_CLI);
        } else {
            (void)snprintf(cli, sizeof(cli), "build/nx-fdholder");
        }
        (void)execl(cli, cli, "serve", path, "-x", cdb, (char *)NULL);
        _exit(127);
    }
    if (child < 0) {
        return -1;
    }
    for (int i = 0; i < 200; i++) {
        if (access(path, F_OK) == 0) {
            return child;
        }
        {
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return child;
}

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static int mkdir_p(const char *path)
{
    char tmp[512];
    size_t len;
    (void)snprintf(tmp, sizeof(tmp), "%.511s", path);
    len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && access(tmp, F_OK) != 0) {
                return -1;
            }
            *p = '/';
        }
    }
    return (mkdir(tmp, 0700) == 0 || access(tmp, F_OK) == 0) ? 0 : -1;
}

static int touch(const char *path, const char *line)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }
    if (line != NULL) {
        (void)fprintf(f, "%s\n", line);
    }
    (void)fclose(f);
    return 0;
}

static pid_t serve_child(const char *path, const char *rules, const char *ready)
{
    pid_t child = fork();
    if (child == 0) {
        nx_fdholder holder;
        bool served;
        int fd;
        (void)alarm(15);
        if (nx_fdholder_open_rules(&holder, path, rules) != NX_OK) {
            _exit(1);
        }
        fd = open(ready, O_WRONLY | O_CREAT, 0600);
        if (fd >= 0) {
            if (write(fd, "r", 1) != 1) {
                _exit(1);
            }
            (void)close(fd);
        }
        while (nx_fdholder_step(&holder, 400, &served) == NX_OK) {
            /* parent kills us */
        }
        nx_fdholder_close(&holder);
        _exit(0);
    }
    return child;
}

static int wait_ready(const char *ready)
{
    int i;
    for (i = 0; i < 100; i++) {
        if (access(ready, F_OK) == 0) {
            return 0;
        }
        {
            struct timespec ts = {0, 20 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return -1;
}


typedef struct {
    char key[64];
    unsigned char data[256];
    size_t data_len;
    uint32_t hash;
    uint32_t pos;
} cdb_rule;

static uint32_t cdb_hash_text(const char *s)
{
    uint32_t h = 5381;
    while (*s != '\0') {
        h = (h * 33u) ^ (unsigned char)*s++;
    }
    return h;
}

static void put_u32le(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xff);
    p[1] = (unsigned char)((v >> 8) & 0xff);
    p[2] = (unsigned char)((v >> 16) & 0xff);
    p[3] = (unsigned char)((v >> 24) & 0xff);
}

static void put_u16be(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)(v & 0xff);
}

static size_t env_add(char *buf, size_t off, const char *name, const char *value)
{
    size_t n = strlen(name);
    size_t v = strlen(value);
    memcpy(buf + off, name, n);
    buf[off + n] = '=';
    memcpy(buf + off + n + 1, value, v);
    off += n + 1 + v;
    buf[off++] = '\0';
    return off;
}

static int cdb_add_allow(cdb_rule *r, const char *key, const char *env, size_t env_len)
{
    if (env_len > 4096 || strlen(key) >= sizeof(r->key)) {
        return -1;
    }
    (void)snprintf(r->key, sizeof(r->key), "%s", key);
    r->data[0] = 'A';
    put_u16be(r->data + 1, (unsigned int)env_len);
    memcpy(r->data + 3, env, env_len);
    put_u16be(r->data + 3 + env_len, 0);
    r->data_len = 5 + env_len;
    r->hash = cdb_hash_text(r->key);
    return 0;
}

static int cdb_add_deny(cdb_rule *r, const char *key)
{
    if (strlen(key) >= sizeof(r->key)) {
        return -1;
    }
    (void)snprintf(r->key, sizeof(r->key), "%s", key);
    r->data[0] = 'D';
    r->data_len = 1;
    r->hash = cdb_hash_text(r->key);
    return 0;
}

static int cdb_write(const char *path, cdb_rule *rules, size_t count)
{
    unsigned char file[16384];
    uint32_t table_pos[256];
    uint32_t table_slots[256];
    uint32_t table_fill[256];
    size_t off = 2048;
    size_t i;
    int fd;

    if (count > 16) {
        return -1;
    }
    memset(file, 0, sizeof(file));
    memset(table_pos, 0, sizeof(table_pos));
    memset(table_slots, 0, sizeof(table_slots));
    memset(table_fill, 0, sizeof(table_fill));
    for (i = 0; i < count; i++) {
        uint32_t klen = (uint32_t)strlen(rules[i].key);
        rules[i].pos = (uint32_t)off;
        if (off + 8 + klen + rules[i].data_len > sizeof(file)) {
            return -1;
        }
        put_u32le(file + off, klen);
        put_u32le(file + off + 4, (uint32_t)rules[i].data_len);
        memcpy(file + off + 8, rules[i].key, klen);
        memcpy(file + off + 8 + klen, rules[i].data, rules[i].data_len);
        off += 8 + klen + rules[i].data_len;
        table_slots[rules[i].hash & 255u]++;
    }
    for (i = 0; i < 256; i++) {
        if (table_slots[i] != 0) {
            table_pos[i] = (uint32_t)off;
            off += table_slots[i] * 8u;
            if (off > sizeof(file)) {
                return -1;
            }
        }
        put_u32le(file + i * 8u, table_pos[i]);
        put_u32le(file + i * 8u + 4u, table_slots[i]);
    }
    for (i = 0; i < count; i++) {
        uint32_t table = rules[i].hash & 255u;
        uint32_t slot = table_pos[table] + table_fill[table] * 8u;
        put_u32le(file + slot, rules[i].hash);
        put_u32le(file + slot + 4u, rules[i].pos);
        table_fill[table]++;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return -1;
    }
    if (write(fd, file, off) != (ssize_t)off) {
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static int test_cdb_rules(const char *base)
{
    char dir[300];
    char path[320];
    char path2[320];
    char cdb[320];
    char cdb2[320];
    char ready2[320];
    char allow_env[300];
    char key[64];
    size_t envlen = 0;
    uid_t uid = geteuid();
    cdb_rule rules[2];
    pid_t child;
    int sv[2];
    int got = -1;
    char ids[4][NX_FDHOLDER_ID_MAX];
    size_t count = 0;

    (void)snprintf(dir, sizeof(dir), "%s/cdb", base);
    CHECK(mkdir(dir, 0700) == 0);
    (void)snprintf(path, sizeof(path), "%s/cdb.sock", dir);
    (void)snprintf(path2, sizeof(path2), "%s/deny.sock", dir);
    (void)snprintf(cdb, sizeof(cdb), "%s/rules.cdb", dir);
    (void)snprintf(cdb2, sizeof(cdb2), "%s/deny.cdb", dir);
    (void)snprintf(ready2, sizeof(ready2), "%s/deny.ready", dir);
    {
        char bad[320];
        char bad_sock[320];
        nx_fdholder holder;
        FILE *bf;
        (void)snprintf(bad, sizeof(bad), "%s/bad.cdb", dir);
        (void)snprintf(bad_sock, sizeof(bad_sock), "%s/bad.sock", dir);
        bf = fopen(bad, "w");
        CHECK(bf != NULL);
        (void)fputs("not a cdb", bf);
        (void)fclose(bf);
        CHECK(nx_fdholder_open_rules(&holder, bad_sock, bad) == NX_ERR_INVALID_ARGUMENT);
    }
    envlen = env_add(allow_env, envlen, "S6_FDHOLDER_STORE_REGEX", "^cdb\\.");
    envlen = env_add(allow_env, envlen, "S6_FDHOLDER_RETRIEVE_REGEX", "^cdb\\.");
    envlen = env_add(allow_env, envlen, "S6_FDHOLDER_LIST", "");
    envlen = env_add(allow_env, envlen, "S6_FDHOLDER_GETDUMP", "");
    (void)snprintf(key, sizeof(key), "uid/%lu", (unsigned long)uid);
    CHECK(cdb_add_allow(&rules[0], key, allow_env, envlen) == 0);
    CHECK(cdb_write(cdb, rules, 1) == 0);

    child = serve_cli(path, cdb);
    CHECK(child > 0);
    CHECK(access(path, F_OK) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(nx_fdholder_store(path, "cdb.one", sv[0], 0) == NX_OK);
    CHECK(nx_fdholder_store(path, "other", sv[1], 0) == NX_ERR_PERMISSION);
    close(sv[1]);
    CHECK(nx_fdholder_retrieve(path, "cdb.one", false, &got) == NX_OK);
    CHECK(got >= 0);
    close(got);
    CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
    CHECK(count == 1 && strcmp(ids[0], "cdb.one") == 0);
    CHECK(nx_fdholder_getdump(path, ids, (int[4]){-1, -1, -1, -1}, 4, &count) == NX_OK);
    (void)kill(child, SIGTERM);
    (void)waitpid(child, NULL, 0);

    CHECK(cdb_add_deny(&rules[0], "uid/default") == 0);
    CHECK(cdb_write(cdb2, rules, 1) == 0);
    child = serve_child(path2, cdb2, ready2);
    CHECK(child > 0);
    CHECK(wait_ready(ready2) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(nx_fdholder_store(path2, "cdb.one", sv[0], 0) == NX_ERR_IO);
    close(sv[0]);
    close(sv[1]);
    (void)kill(child, SIGTERM);
    (void)waitpid(child, NULL, 0);
    (void)unlink(path);
    (void)unlink(path2);
    (void)unlink(ready2);
    return 0;
}

int main(void)
{
    char dir[] = "/tmp/nx-fdh-rules-XXXXXX";
    char rules[300];
    char rules_uid[400];
    char rules_env[640];
    char path1[300];
    char path2[300];
    char ready1[300];
    char ready2[300];
    uid_t uid = geteuid();
    pid_t c1;
    pid_t c2;
    int sv[2];
    int got = -1;
    char ids[4][NX_FDHOLDER_ID_MAX];
    size_t count = 0;

    if (mkdtemp(dir) == NULL) {
        return 1;
    }
    (void)snprintf(rules, sizeof(rules), "%s/rules", dir);
    (void)snprintf(rules_uid, sizeof(rules_uid), "%s/uid/%lu", rules, (unsigned long)uid);
    (void)snprintf(rules_env, sizeof(rules_env), "%s/env", rules_uid);
    CHECK(mkdir_p(rules_env) == 0);
    (void)snprintf(path1, sizeof(path1), "%s/noallow.sock", dir);
    (void)snprintf(path2, sizeof(path2), "%s/allow.sock", dir);
    (void)snprintf(ready1, sizeof(ready1), "%s/noallow.ready", dir);
    (void)snprintf(ready2, sizeof(ready2), "%s/allow.ready", dir);

    /* No allow file for our uid yet: the connection must be dropped. */
    c1 = serve_child(path1, rules, ready1);
    CHECK(c1 > 0);
    CHECK(wait_ready(ready1) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(nx_fdholder_store(path1, "svc.one", sv[0], 0) == NX_ERR_IO);
    close(sv[0]);
    close(sv[1]);

    {
        char regex_path[640];
        char list_path[640];
        (void)snprintf(regex_path, sizeof(regex_path), "%.300s/S6_FDHOLDER_STORE_REGEX", rules_env);
        CHECK(touch(regex_path, "^svc\\.") == 0);
        (void)snprintf(regex_path, sizeof(regex_path), "%.300s/S6_FDHOLDER_RETRIEVE_REGEX", rules_env);
        CHECK(touch(regex_path, "^svc\\.") == 0);
        (void)snprintf(list_path, sizeof(list_path), "%.300s/S6_FDHOLDER_LIST", rules_env);
        CHECK(touch(list_path, NULL) == 0); /* list is still denied below: remove it */
        CHECK(unlink(list_path) == 0);
    }

    /* Allow our uid, restrict ids to the svc. prefix. */
    {
        char allow[420];
        (void)snprintf(allow, sizeof(allow), "%s/allow", rules_uid);
        CHECK(touch(allow, NULL) == 0);
    }
    c2 = serve_child(path2, rules, ready2);
    CHECK(c2 > 0);
    CHECK(wait_ready(ready2) == 0);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(nx_fdholder_store(path2, "svc.one", sv[0], 0) == NX_OK);
    close(sv[0]);
    CHECK(nx_fdholder_store(path2, "other", sv[1], 0) == NX_ERR_PERMISSION);
    close(sv[1]);
    CHECK(nx_fdholder_retrieve(path2, "svc.one", false, &got) == NX_OK);
    CHECK(got >= 0);
    close(got);
    CHECK(nx_fdholder_list(path2, ids, 4, &count) == NX_ERR_PERMISSION);
    CHECK(nx_fdholder_getdump(path2, ids, (int[4]){-1, -1, -1, -1}, 4, &count) ==
          NX_ERR_PERMISSION);

    {
        char flag[640];
        (void)snprintf(flag, sizeof(flag), "%.300s/S6_FDHOLDER_LIST", rules_env);
        CHECK(touch(flag, NULL) == 0);
        (void)snprintf(flag, sizeof(flag), "%.300s/S6_FDHOLDER_GETDUMP", rules_env);
        CHECK(touch(flag, NULL) == 0);
    }
    CHECK(nx_fdholder_list(path2, ids, 4, &count) == NX_OK);
    CHECK(count == 1 && strcmp(ids[0], "svc.one") == 0);

    {
        char flag[640];
        const char *dump_ids[1] = {"svc.two"};
        int dump_fds[1];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        dump_fds[0] = sv[0];
        CHECK(nx_fdholder_setdump(path2, dump_ids, dump_fds, 1) == NX_ERR_PERMISSION);
        (void)snprintf(flag, sizeof(flag), "%.300s/S6_FDHOLDER_SETDUMP", rules_env);
        CHECK(touch(flag, NULL) == 0);
        CHECK(nx_fdholder_setdump(path2, dump_ids, dump_fds, 1) == NX_OK);
        close(sv[0]);
        close(sv[1]);
    }

    /* The activation module retrieves a listener through the same rules. */
    {
        char listen_path[320];
        char unit_dir[340];
        char unit_file[400];
        int lfd;
        struct sockaddr_un un;
        nx_activation act;
        nx_unit_diag diag;
        FILE *f;

        (void)snprintf(listen_path, sizeof(listen_path), "%s/access.sock", dir);
        lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        CHECK(lfd >= 0);
        memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        CHECK(strlen(listen_path) < sizeof(un.sun_path) - 1);
        (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", listen_path);
        CHECK(bind(lfd, (struct sockaddr *)&un, sizeof(un)) == 0);
        CHECK(listen(lfd, 16) == 0);
        CHECK(nx_fdholder_store(path2, "svc.listen", lfd, 0) == NX_OK);
        close(lfd);
        (void)snprintf(unit_dir, sizeof(unit_dir), "%s/units", dir);
        (void)mkdir(unit_dir, 0700);
        (void)snprintf(unit_file, sizeof(unit_file), "%s/access.socket", unit_dir);
        f = fopen(unit_file, "w");
        CHECK(f != NULL);
        (void)fprintf(f, "[Socket]\nFdHolder=%s\nFdHolderId=svc.listen\nService=echo\n", path2);
        (void)fclose(f);
        nx_activation_init(&act);
        CHECK(nx_activation_load_dir(&act, unit_dir, &diag) == NX_OK);
        CHECK(nx_activation_prepare(&act) == NX_OK);
        CHECK(nx_activation_find(&act, "access") != NULL);
        nx_activation_close(&act);
        (void)unlink(listen_path);
    }

    CHECK(test_cdb_rules(dir) == 0);

    (void)kill(c1, SIGTERM);
    (void)kill(c2, SIGTERM);
    (void)waitpid(c1, NULL, 0);
    (void)waitpid(c2, NULL, 0);
    (void)unlink(path1);
    (void)unlink(path2);
    (void)unlink(ready1);
    (void)unlink(ready2);
    (void)rmdir(dir);
    (void)printf("fdholder access checks passed\n");
    return 0;
}
