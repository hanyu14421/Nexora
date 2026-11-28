#define _GNU_SOURCE

#include "harness.h"
#include "nexora/environment/cgroup-bases.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void make_path(char *out, size_t cap, const char *base, const char *suffix)
{
    size_t base_len = strlen(base);
    size_t suffix_len = strlen(suffix);

    if (base_len + suffix_len + 1u > cap) {
        abort();
    }
    memcpy(out, base, base_len);
    memcpy(out + base_len, suffix, suffix_len + 1u);
}

static int write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }
    if (fputs(text, f) == EOF) {
        (void)fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

static void expect_bases(const char *mountinfo, const char *self, const char **expected,
                         size_t want)
{
    char root[64] = "/tmp/nxmountXXXXXX";
    char dir[512];
    char path[512];
    char text[512];
    char out[4][NX_CGROUP_BASE_STRIDE];
    size_t count;

    memset(out, 0, sizeof(out));
    NX_CHECK(mkdtemp(root) != NULL);
    make_path(dir, sizeof(dir), root, "/proc");
    NX_CHECK_INT(mkdir(dir, 0700), 0);
    make_path(path, sizeof(path), dir, "/self");
    NX_CHECK_INT(mkdir(path, 0700), 0);
    make_path(dir, sizeof(dir), root, "/proc/self");
    make_path(path, sizeof(path), dir, "/cgroup");
    make_path(text, sizeof(text), "0::", self);
    {
        size_t len = strlen(text);
        if (len + 2u > sizeof(text)) {
            abort();
        }
        text[len] = '\n';
        text[len + 1u] = '\0';
    }
    NX_CHECK_INT(write_text(path, text), 0);
    make_path(path, sizeof(path), dir, "/mountinfo");
    NX_CHECK_INT(write_text(path, mountinfo), 0);

    count = nx_cgroup_discover_v2_bases(root, (char *)out, sizeof(out[0]), 4);
    NX_CHECK_INT(count, want);
    for (size_t i = 0; i < want; i++) {
        NX_CHECK_STR(out[i], expected[i]);
    }

    (void)unlink(path);
    make_path(path, sizeof(path), dir, "/cgroup");
    (void)unlink(path);
    (void)rmdir(dir);
    make_path(dir, sizeof(dir), root, "/proc");
    (void)rmdir(dir);
    (void)rmdir(root);
}

static void nx_test_default_and_nondefault_mounts(void)
{
    const char *standard[] = {"/sys/fs/cgroup"};
    const char *custom[] = {"/run/cg2"};
    const char *joined[] = {"/run/cg2/user.slice/app"};

    expect_bases("30 20 0:25 / /sys/fs/cgroup rw,nosuid - cgroup2 cgroup2 rw\n",
                 "/", standard, 1);
    expect_bases("30 20 0:25 / /run/cg2 rw - cgroup2 cgroup2 rw\n", "/", custom, 1);
    expect_bases("30 20 0:25 / /run/cg2 rw - cgroup2 cgroup2 rw\n",
                 "/user.slice/app", joined, 1);
}

static void nx_test_mount_root_and_escape(void)
{
    const char *rooted =
        "30 20 0:25 /delegated /run/cg rw - cgroup2 cgroup2 rw\n";
    const char *at_root[] = {"/run/cg"};
    const char *child[] = {"/run/cg/child"};

    const char *escaped[] = {"/run/cg root"};
    const char *root_mount[] = {"/user"};

    expect_bases(rooted, "/delegated", at_root, 1);
    expect_bases(rooted, "/delegated/child", child, 1);
    /* `/x` is not under mount root `/delegated`; the mount must be rejected
     * instead of fabricating `/run/cg/x`. */
    expect_bases(rooted, "/x", NULL, 0);
    expect_bases("30 20 0:25 / /run/cg\\040root rw - cgroup2 cgroup2 rw\n",
                 "/", escaped, 1);
    expect_bases("30 20 0:25 / / rw - cgroup2 cgroup2 rw\n", "/user", root_mount, 1);
}

static void nx_test_collects_all_candidates(void)
{
    const char *expected[] = {"/missing/delegated/child", "/run/cg/child"};
    const char *text =
        "40 20 0:40 / /missing rw - cgroup2 cgroup2 rw\n"
        "41 20 0:41 /delegated /run/cg rw - cgroup2 cgroup2 rw\n";

    expect_bases(text, "/delegated/child", expected, 2);
}

static void nx_test_ignores_non_unified_and_rejects_malformed(void)
{
    const char *only_v2[] = {"/run/cg2"};
    const char *mixed =
        "20 10 0:20 / /sys/fs/cgroup rw - cgroup cgroup rw\n"
        "30 20 0:25 / /run/cg2 rw - cgroup2 cgroup2 rw\n";
    const char *malformed =
        "30 20 0:25 / /run/cg\\777 rw - cgroup2 cgroup2 rw\n";
    const char *v1only =
        "20 10 0:20 / /sys/fs/cgroup rw - cgroup cgroup rw\n";

    expect_bases(mixed, "/", only_v2, 1);
    expect_bases(malformed, "/", NULL, 0);
    expect_bases(v1only, "/", NULL, 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_default_and_nondefault_mounts);
    NX_RUN(nx_test_mount_root_and_escape);
    NX_RUN(nx_test_collects_all_candidates);
    NX_RUN(nx_test_ignores_non_unified_and_rejects_malformed);
    NX_TEST_END();
}
