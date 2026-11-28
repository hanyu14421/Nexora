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


/* Bare relative names have no '/' to re-derive a basename at cleanup time;
 * close must still remove exactly the socket it created, and the same name
 * must be immediately reusable. */
static void nx_test_fdholder_bare_relative_cleanup(void)
{
    char root[256];
    char old_cwd[512];
    nx_fdholder holder;
    nx_fdholder again;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-relative"));
    NX_CHECK(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
    NX_CHECK_INT(chdir(root), 0);
    NX_CHECK_INT(nx_fdholder_open(&holder, "holder.sock"), NX_OK);
    NX_CHECK(access("holder.sock", F_OK) == 0);
    nx_fdholder_close(&holder);
    NX_CHECK(access("holder.sock", F_OK) != 0);
    NX_CHECK_INT(nx_fdholder_open(&again, "holder.sock"), NX_OK);
    nx_fdholder_close(&again);
    NX_CHECK(access("holder.sock", F_OK) != 0);

    /* "./name" must behave the same as the bare form. */
    NX_CHECK_INT(nx_fdholder_open(&holder, "./holder.sock"), NX_OK);
    NX_CHECK(access("./holder.sock", F_OK) == 0);
    nx_fdholder_close(&holder);
    NX_CHECK(access("./holder.sock", F_OK) != 0);
    NX_CHECK_INT(chdir(old_cwd), 0);
}

/* Renaming an ancestor directory after open must not break cleanup: the
 * dirfd still names the original directory object, so the socket disappears
 * with it. */
static void nx_test_fdholder_cleanup_survives_parent_rename(void)
{
    char root[256];
    char sub[320];
    char moved[320];
    char path[400];
    char moved_path[400];
    nx_fdholder holder;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-rename"));
    (void)snprintf(sub, sizeof(sub), "%s/sub", root);
    (void)snprintf(moved, sizeof(moved), "%s/moved", root);
    NX_CHECK_INT(mkdir(sub, 0700), 0);
    (void)snprintf(path, sizeof(path), "%s/h.sock", sub);
    (void)snprintf(moved_path, sizeof(moved_path), "%s/h.sock", moved);
    NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_OK);
    NX_CHECK_INT(rename(sub, moved), 0);
    nx_fdholder_close(&holder);
    NX_CHECK(access(moved_path, F_OK) != 0);
    NX_CHECK(access(sub, F_OK) != 0);
}


/* The /proc/self/fd prefix adds bytes that the original length check never
 * accounted for. A truncated procfs path must fail before bind(), never
 * create a socket under a shortened basename. */
static void nx_test_fdholder_proc_path_length_boundary(void)
{
    char root[256];
    char old_cwd[512];
    char name[128];
    char path[400];
    nx_fdholder holder;
    size_t i;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "pathown-length"));
    NX_CHECK(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
    NX_CHECK_INT(chdir(root), 0);
    NX_CHECK_INT(mkdir("d", 0700), 0);

    /* 105-char basename: "d/" + name is 107 bytes (legal AF_UNIX length),
     * but "/proc/self/fd/<n>/d/..." exceeds 108. */
    for (i = 0; i < 105; i++) {
        name[i] = 'a';
    }
    name[105] = '\0';
    (void)snprintf(path, sizeof(path), "d/%s", name);
    NX_CHECK(strlen(path) < 108);
    NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(access(path, F_OK) != 0);
    /* No truncated prefix may exist either. */
    {
        char short_name[64];
        (void)snprintf(short_name, sizeof(short_name), "d/%.40s", name);
        NX_CHECK(access(short_name, F_OK) != 0);
    }

    /* A basename that fits both limits still works and cleans up. */
    for (i = 0; i < 70; i++) {
        name[i] = 'b';
    }
    name[70] = '\0';
    (void)snprintf(path, sizeof(path), "d/%s", name);
    NX_CHECK_INT(nx_fdholder_open(&holder, path), NX_OK);
    NX_CHECK(access(path, F_OK) == 0);
    nx_fdholder_close(&holder);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK_INT(chdir(old_cwd), 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_close_removes_own_socket);
    NX_RUN(nx_test_close_does_not_unlink_replacement);
    NX_RUN(nx_test_fdholder_close_keeps_replacement);
    NX_RUN(nx_test_fdholder_stale_probe_keeps_replacement);
    NX_RUN(nx_test_fdholder_rejects_untrusted_parent);
    NX_RUN(nx_test_fdholder_bare_relative_cleanup);
    NX_RUN(nx_test_fdholder_cleanup_survives_parent_rename);
    NX_RUN(nx_test_fdholder_proc_path_length_boundary);
    NX_TEST_END();
}
