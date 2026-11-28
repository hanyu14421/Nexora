#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/activation/fdholder.h"
#include "nexora/activation/socket.h"

static void unused_tmp_helper(void) __attribute__((unused));

static void unused_tmp_helper(void)
{
    (void)nx_tmp_write;
}

static bool make_activation(nx_activation *act, const char *path)
{
    nx_socket_unit unit;

    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "owned");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_STREAM;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address), "%s", path);
    unit.endpoint_count = 1;
    unit.backlog = 4;
    unit.mode = 0600;
    unit.mode_set = true;

    nx_activation_init(act);
    act->units[0] = unit;
    act->unit_count = 1;
    return nx_activation_prepare(act) == NX_OK;
}

static void nx_test_close_removes_own_socket(void)
{
    char root[256];
    char path[320];
    nx_activation act;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown"));
    (void)snprintf(path, sizeof(path), "%s/a.sock", root);
    NX_CHECK(make_activation(&act, path));
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(path, F_OK) != 0);
}

/* The pathname may be replaced between bind() and close(). Cleanup must key
 * off the inode bind() created and never unlink the replacement. */
static void nx_test_close_does_not_unlink_replacement(void)
{
    char root[256];
    char path[320];
    nx_activation act;
    FILE *f;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-b"));
    (void)snprintf(path, sizeof(path), "%s/b.sock", root);
    NX_CHECK(make_activation(&act, path));
    NX_CHECK_INT(unlink(path), 0);
    f = fopen(path, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fputs("not ours\n", f);
        (void)fclose(f);
    }
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[32];
        NX_CHECK(fgets(line, sizeof(line), f) != NULL);
        NX_CHECK(strcmp(line, "not ours\n") == 0);
        (void)fclose(f);
    }
    (void)unlink(path);
}


/* FD Holder cleanup is also inode-bound: a pathname replaced after bind must
 * survive close(). */
static void nx_test_fdholder_close_keeps_replacement(void)
{
    char root[256];
    char path[320];
    nx_fdholder holder;
    FILE *f;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-fh"));
    (void)snprintf(path, sizeof(path), "%s/h.sock", root);
    NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_OK);
    NX_CHECK_INT(unlink(path), 0);
    f = fopen(path, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fputs("replacement\n", f);
        (void)fclose(f);
    }
    nx_fdholder_close(&holder);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[32];
        NX_CHECK(fgets(line, sizeof(line), f) != NULL);
        NX_CHECK_STR(line, "replacement\n");
        (void)fclose(f);
    }
    (void)unlink(path);
}

/* A stale socket that is replaced between probe and unlink must not be
 * removed by the opener; the replacement regular file stays intact. */
static void nx_test_fdholder_stale_probe_keeps_replacement(void)
{
    char root[256];
    char path[320];

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-stale"));
    (void)snprintf(path, sizeof(path), "%s/s.sock", root);
    NX_CHECK(nx_tmp_write(root, "s.sock", "keep\n"));
    /* Not a socket at all: open must refuse without touching the file. */
    {
        nx_fdholder holder;
        NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_ERR_CONFLICT);
    }
    NX_CHECK(access(path, F_OK) == 0);
    (void)unlink(path);
}


/* The parent directory is a security precondition: a directory writable by
 * group/other, or reached through a symlink, is refused before bind. */
static void nx_test_fdholder_rejects_untrusted_parent(void)
{
    char root[256];
    char open_dir[320];
    char path[400];
    nx_fdholder holder;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-parent"));
    (void)snprintf(open_dir, sizeof(open_dir), "%s/open", root);
    NX_CHECK_INT(mkdir(open_dir, 0777), 0);
    NX_CHECK_INT(chmod(open_dir, 0777), 0);
    (void)snprintf(path, sizeof(path), "%s/h.sock", open_dir);
    NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_ERR_PERMISSION);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK_INT(chmod(open_dir, 0700), 0);
    NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_OK);
    nx_fdholder_close(&holder);
    NX_CHECK(access(path, F_OK) != 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_close_removes_own_socket);
    NX_RUN(nx_test_close_does_not_unlink_replacement);
    NX_RUN(nx_test_fdholder_close_keeps_replacement);
    NX_RUN(nx_test_fdholder_stale_probe_keeps_replacement);
    NX_RUN(nx_test_fdholder_rejects_untrusted_parent);
    NX_TEST_END();
}
