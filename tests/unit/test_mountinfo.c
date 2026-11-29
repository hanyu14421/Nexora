#include "nexora/environment/mountinfo.h"
#include "harness.h"

static void nx_test_host_root(void)
{
    nx_mountinfo_info info;
    const char *text = "254 189 0:47 / / rw,relatime shared:1 - ext4 /dev/vda1 rw\n"
                       "267 254 0:22 / /sys ro,nosuid - sysfs sysfs rw\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK(info.root_mounted);
    NX_CHECK(!info.root_overlay);
    NX_CHECK(!info.root_virtiofs);
    NX_CHECK_STR(info.root_fstype, "ext4");
    NX_CHECK_INT(info.entry_count, 2);
}

static void nx_test_docker_overlay(void)
{
    nx_mountinfo_info info;
    const char *text =
        "254 189 0:47 / / rw,relatime - overlay overlay rw,"
        "lowerdir=/var/lib/docker/overlay2/l/ABC,upperdir=/var/lib/docker/overlay2/ABC/diff\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK(info.root_mounted);
    NX_CHECK(info.root_overlay);
    NX_CHECK(info.overlay_over_container_storage);
    NX_CHECK_STR(info.root_fstype, "overlay");
    NX_CHECK_STR(info.root_source, "overlay");
}

static void nx_test_kata_root(void)
{
    nx_mountinfo_info info;
    const char *text =
        "254 189 0:47 / / rw,relatime - overlay overlay rw,"
        "lowerdir=/run/kata-containers/sandbox/nydus/lower_dir,"
        "upperdir=/run/kata-containers/sandbox/block/snapshot/fs\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK(info.root_overlay);
    NX_CHECK(info.overlay_over_container_storage);
}

static void nx_test_virtiofs_root(void)
{
    nx_mountinfo_info info;
    const char *text = "254 189 0:47 / / rw,relatime - virtiofs virtiofs rw\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK(info.root_virtiofs);
}

static void nx_test_cgroup_mounts(void)
{
    nx_mountinfo_info info;
    const char *text =
        "268 267 0:27 / /sys/fs/cgroup ro,nosuid - cgroup2 cgroup2 rw,nsdelegate\n"
        "269 254 0:28 / /sys/fs/cgroup/memory rw,nosuid - cgroup cgroup rw,memory\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK(info.cgroup_v2_mounted);
    NX_CHECK(info.cgroup_v1_mounted);
}

static void nx_test_storage_path_mount(void)
{
    nx_mountinfo_info info;
    const char *text = "700 254 0:60 / /var/lib/docker rw,relatime - ext4 /dev/vdb rw\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK(info.container_storage_paths);
    NX_CHECK(!info.root_overlay);
}

static void nx_test_malformed(void)
{
    nx_mountinfo_info info;
    const char *text = "garbage line\n"
                       "1 2 3 4 5\n"
                       "254 189 0:47 / / rw,relatime - overlay overlay rw\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK_INT(info.entry_count, 1);
    NX_CHECK(info.root_overlay);
}

static void nx_test_escaped_mount_paths_are_decoded(void)
{
    nx_mountinfo_info info;
    /* The first record has a literal \040 (escaped space); the second uses
     * \143 for "c" so a raw, undecoded token would not contain "docker". */
    const char *text =
        "700 254 0:60 / /var/lib/foo\\040bar rw,relatime - ext4 /dev/vdb rw\n"
        "701 254 0:61 / /var/lib/do\\143ker rw,relatime - ext4 /dev/vdb rw\n";

    nx_mountinfo_info_init(&info);
    NX_CHECK_INT(nx_mountinfo_parse(text, &info), NX_OK);
    NX_CHECK_INT(info.entry_count, 2);
    NX_CHECK(info.container_storage_paths);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_host_root);
    NX_RUN(nx_test_docker_overlay);
    NX_RUN(nx_test_kata_root);
    NX_RUN(nx_test_virtiofs_root);
    NX_RUN(nx_test_cgroup_mounts);
    NX_RUN(nx_test_storage_path_mount);
    NX_RUN(nx_test_malformed);
    NX_RUN(nx_test_escaped_mount_paths_are_decoded);
    NX_TEST_END();
}
