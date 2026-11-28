#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_close_removes_own_socket);
    NX_RUN(nx_test_close_does_not_unlink_replacement);
    NX_TEST_END();
}
