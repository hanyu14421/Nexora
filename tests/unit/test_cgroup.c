#define _GNU_SOURCE
#include "nexora/environment/cgroup.h"
#include "nexora/environment/cgroup-bases.h"
#include "harness.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_parse_self_v2(void)
{
    nx_cgroup_info info;

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_self("0::/user.slice/session-2.scope\n", &info), NX_OK);
    NX_CHECK(info.self_declares_v2);
    NX_CHECK_STR(info.self_path, "/user.slice/session-2.scope");
    NX_CHECK_INT(info.controller_count, 0);
}

static void nx_test_parse_self_v1(void)
{
    nx_cgroup_info info;

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_self("12:cpuset:/docker/abc\n11:memory:/docker/mem\n"
                                      "10:cpu,cpuacct:/docker/cpu\n",
                                      &info),
                 NX_OK);
    NX_CHECK_INT(info.self_v1_lines, 3);
    NX_CHECK(!info.self_declares_v2);
    NX_CHECK_STR(info.self_path, "/docker/abc");
    NX_CHECK_INT(info.controller_count, 4);
    NX_CHECK_STR(info.controllers[0], "cpuset");
    NX_CHECK_INT(info.v1_self_stored, 3);
    NX_CHECK_STR(info.v1_self_entries[0].path, "/docker/abc");
    NX_CHECK_STR(info.v1_self_entries[1].path, "/docker/mem");
    NX_CHECK_STR(info.v1_self_entries[2].controllers, "cpu,cpuacct");
}

static void nx_test_parse_self_completeness(void)
{
    nx_cgroup_info info;

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_self("0::/x", &info), NX_OK);
    NX_CHECK(info.self_no_final_newline);
    NX_CHECK(!info.self_malformed);

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_self("broken\n0::/x\n", &info), NX_OK);
    NX_CHECK(info.self_malformed);

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_self("0::\n", &info), NX_ERR_PARSE);
    NX_CHECK(info.self_malformed);
}

static void nx_test_parse_mounts_multiple_and_escaped(void)
{
    nx_cgroup_info info;
    const char *text =
        "268 254 0:26 / /sys/fs/cgroup/cpuset rw - cgroup cgroup rw,cpuset\n"
        "269 254 0:27 / /run/cg\\040one rw - cgroup2 cgroup2 rw\n"
        "270 254 0:28 /delegated /run/cg2 rw - cgroup2 cgroup2 rw\n";

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_mounts(text, &info), NX_OK);
    NX_CHECK(info.mounted_v1 && info.mounted_v2);
    NX_CHECK_INT(info.v1_mount_stored, 1);
    NX_CHECK_STR(info.v1_mount_entries[0].mountpoint, "/sys/fs/cgroup/cpuset");
    NX_CHECK_STR(info.v1_mount_entries[0].controllers, "cpuset");
    NX_CHECK_INT(info.v2_mount_count, 2);
    NX_CHECK_STR(info.v2_mountpoints[0], "/run/cg one");
    NX_CHECK_STR(info.v2_roots[1], "/delegated");
    NX_CHECK(!info.mountinfo_truncated);
    NX_CHECK(!info.mountinfo_malformed);
}

static void nx_test_parse_mounts_rejects_incomplete(void)
{
    nx_cgroup_info info;
    char overlong[1300];
    const char *no_newline =
        "30 20 0:25 / /run/cg rw - cgroup2 cgroup2 rw";

    memset(overlong, 'x', sizeof(overlong));
    overlong[sizeof(overlong) - 2] = '\n';
    overlong[sizeof(overlong) - 1] = '\0';
    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_mounts(overlong, &info), NX_OK);
    NX_CHECK(info.mountinfo_truncated);
    NX_CHECK(!info.mounted_v2);

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_mounts(no_newline, &info), NX_OK);
    NX_CHECK(info.mountinfo_truncated);
    NX_CHECK(!info.mounted_v2);

    nx_cgroup_info_init(&info);
    NX_CHECK_INT(nx_cgroup_parse_mounts("too few fields\n", &info), NX_OK);
    NX_CHECK(info.mountinfo_malformed);
}

static void nx_test_capacity_and_field_overflow(void)
{
    nx_cgroup_info info;
    char text[4096];
    size_t used = 0;

    nx_cgroup_info_init(&info);
    for (int i = 0; i < NX_CGROUP_MAX_V1 + 1; i++) {
        int n = snprintf(text + used, sizeof(text) - used, "12:cpuset:/docker/%02d\n", i);
        NX_CHECK(n > 0);
        used += (size_t)n;
    }
    NX_CHECK_INT(nx_cgroup_parse_self(text, &info), NX_OK);
    NX_CHECK_INT(info.v1_self_stored, NX_CGROUP_MAX_V1);
    NX_CHECK(info.v1_self_overflow);

    nx_cgroup_info_init(&info);
    used = 0;
    for (int i = 0; i < NX_CGROUP_MAX_MOUNTS + 1; i++) {
        int n = snprintf(text + used, sizeof(text) - used,
                         "30 20 0:%d / /cg%02d rw - cgroup2 cgroup2 rw\n", i, i);
        NX_CHECK(n > 0);
        used += (size_t)n;
    }
    NX_CHECK_INT(nx_cgroup_parse_mounts(text, &info), NX_OK);
    NX_CHECK_INT(info.v2_mount_count, NX_CGROUP_MAX_MOUNTS);
    NX_CHECK(info.v2_mount_overflow);

    nx_cgroup_info_init(&info);
    memset(text, 'a', 300);
    text[0] = '0';
    text[1] = ':';
    text[2] = ':';
    text[3] = '/';
    text[301] = '\0';
    NX_CHECK_INT(nx_cgroup_parse_self(text, &info), NX_OK);
    NX_CHECK(info.self_field_truncated);
}

static void nx_test_capability_names(void)
{
    NX_CHECK_STR(nx_cgroup_capability_name(NX_CGROUP_CAP_UNSUPPORTED), "unsupported");
    NX_CHECK_STR(nx_cgroup_capability_name(NX_CGROUP_CAP_UNAVAILABLE), "unavailable");
    NX_CHECK_STR(nx_cgroup_capability_name(NX_CGROUP_CAP_ACCESSIBLE), "accessible");
    NX_CHECK_STR(nx_cgroup_capability_name(NX_CGROUP_CAP_NOT_RUN), "not-run");
}

static void nx_test_scope_depth(void)
{
    NX_CHECK_INT(nx_cgroup_scope_depth("/"), 0);
    NX_CHECK_INT(nx_cgroup_scope_depth("/user.slice/session-2.scope"), 0);
    NX_CHECK_INT(nx_cgroup_scope_depth("/docker/6f1c"), 1);
    NX_CHECK_INT(nx_cgroup_scope_depth("/docker/outer123/docker/inner456"), 2);
    NX_CHECK_INT(nx_cgroup_scope_depth("/kubepods/burstable/pod123/abc"), 1);
    NX_CHECK_INT(nx_cgroup_scope_depth("/kubepods-burstable.slice/pod123/abc"), 1);
    NX_CHECK_INT(nx_cgroup_scope_depth("/libpod-abc.scope"), 1);
    NX_CHECK_INT(nx_cgroup_scope_depth("/system.slice/docker-abc.scope"), 1);
    /* VM / systemd machine slices are not container scope evidence. */
    NX_CHECK_INT(nx_cgroup_scope_depth("/machine.slice/machine-abc.scope"), 0);
    /* Prefix-only matches must not create phantom levels. */
    NX_CHECK_INT(nx_cgroup_scope_depth("/lxcd/foo"), 0);
    NX_CHECK_INT(nx_cgroup_scope_depth("/kubepodsfoo/bar"), 0);
    NX_CHECK_INT(nx_cgroup_scope_depth("/kubepods-helper/bar"), 0);
    NX_CHECK_INT(nx_cgroup_scope_depth("/my-nspawn-car/foo"), 0);
    NX_CHECK_INT(nx_cgroup_scope_depth("/lxc.payload.web/foo"), 1);
    NX_CHECK_INT(nx_cgroup_scope_depth("/nspawn-web/foo"), 1);
}

static void nx_test_detect_malformed_self(void)
{
    nx_cgroup_info info;
    char root[512];
    char bases[4][NX_CGROUP_MOUNT_PATH_MAX * 2u];

    (void)snprintf(root, sizeof(root), "%s/cgroup-self-malformed", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK(info.self_malformed);
    NX_CHECK(info.self_no_final_newline);
    NX_CHECK_INT(info.status, NX_STATUS_ERROR);
    NX_CHECK_INT(info.v2_runtime, NX_CGROUP_CAP_UNAVAILABLE);
    NX_CHECK_INT(nx_cgroup_discover_v2_bases(root, &bases[0][0], sizeof(bases[0]), 4), 0);
}

static void nx_test_detect_fixture_roots(void)
{
    nx_cgroup_info v2;
    nx_cgroup_info v1;
    nx_cgroup_info hybrid;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &v2), NX_OK);
    NX_CHECK_INT(v2.version, NX_CGROUP_V2);
    NX_CHECK_INT(v2.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(v2.container_scope_depth, 0);
    NX_CHECK_INT(v2.v2_runtime, NX_CGROUP_CAP_UNAVAILABLE);

    (void)snprintf(root, sizeof(root), "%s/cgroup-v1", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &v1), NX_OK);
    NX_CHECK_INT(v1.version, NX_CGROUP_V1);
    NX_CHECK_INT(v1.container_scope_depth, 1);
    NX_CHECK(v1.controller_count >= 3);
    NX_CHECK_INT(v1.v1_runtime, NX_CGROUP_CAP_UNSUPPORTED);
    NX_CHECK(v1.v1_self_entries[0].mount_associated);
    NX_CHECK(v1.v1_self_entries[1].mount_associated);
    NX_CHECK(!v1.v1_self_entries[2].mount_associated);

    (void)snprintf(root, sizeof(root), "%s/cgroup-hybrid", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &hybrid), NX_OK);
    NX_CHECK_INT(hybrid.version, NX_CGROUP_HYBRID);
    NX_CHECK_INT(hybrid.container_scope_depth, 1);
    NX_CHECK(hybrid.mounted_v1 && hybrid.mounted_v2);
}

static void nx_test_detect_v1_without_visible_mount(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v1-nomount", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK(!info.mounted_v1);
    NX_CHECK_INT(info.version, NX_CGROUP_V1);
    NX_CHECK_INT(info.self_v1_lines, 3);
    NX_CHECK_INT(info.v1_self_stored, 3);
    NX_CHECK_STR(info.self_path, "/docker/abc");
    NX_CHECK_INT(info.v1_runtime, NX_CGROUP_CAP_UNSUPPORTED);
    NX_CHECK(!info.v1_self_entries[0].mount_associated);
}

static void nx_test_v1_association_uses_controller_and_root(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v1-assoc", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.version, NX_CGROUP_V1);
    NX_CHECK_INT(info.v1_mount_stored, 2);
    NX_CHECK(info.v1_self_entries[0].mount_associated);
    NX_CHECK_INT(info.v1_self_entries[0].associated_mount, 1);
    NX_CHECK_INT(info.v1_self_entries[0].match, NX_CGROUP_V1_MATCH_EXACT);
    NX_CHECK_INT(info.v1_self_entries[0].match_count, 1);
}

static void nx_test_detect_v2_candidates_and_mount_root(void)
{
    nx_cgroup_info multi;
    nx_cgroup_info rooted;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2-multi", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &multi), NX_OK);
    NX_CHECK_INT(multi.version, NX_CGROUP_V2);
    NX_CHECK_INT(multi.v2_mount_count, 2);
    NX_CHECK(multi.controllers_inherited);
    NX_CHECK_INT(multi.v2_runtime, NX_CGROUP_CAP_ACCESSIBLE);
    NX_CHECK(multi.controller_count >= 4);

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2-root", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &rooted), NX_OK);
    NX_CHECK_INT(rooted.version, NX_CGROUP_V2);
    NX_CHECK(rooted.controllers_inherited);
    NX_CHECK_INT(rooted.v2_runtime, NX_CGROUP_CAP_ACCESSIBLE);
    NX_CHECK_INT(rooted.controller_count, 3);
}

static void nx_test_v2_all_candidates_unusable(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2-unusable", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.version, NX_CGROUP_V2);
    NX_CHECK_INT(info.v2_mount_count, 2);
    NX_CHECK(!info.controllers_inherited);
    NX_CHECK(!info.v2_procs_visible);
    NX_CHECK_INT(info.v2_runtime, NX_CGROUP_CAP_UNAVAILABLE);
}


static void nx_test_v1_relation_and_multiple_matches(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v1-partial", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.v1_self_stored, 3);
    NX_CHECK_INT(info.v1_mount_stored, 5);
    /* An empty controller list cannot establish association, so it must not
     * raise match_count; cpu,cpuacct vs two mounts declaring only cpu is a strict
     * mount-set subset, linked twice, never reported as exact. */
    NX_CHECK(info.v1_self_entries[0].mount_associated);
    NX_CHECK_INT(info.v1_self_entries[0].match, NX_CGROUP_V1_MATCH_EXACT);
    NX_CHECK_INT(info.v1_self_entries[0].match_count, 3);
    NX_CHECK_INT(info.v1_self_entries[0].associated_mount, 4);
    NX_CHECK(info.v1_self_entries[1].mount_associated);
    NX_CHECK_INT(info.v1_self_entries[1].match, NX_CGROUP_V1_MATCH_EXACT);
    NX_CHECK_INT(info.v1_self_entries[1].match_count, 1);
    NX_CHECK_STR(info.v1_self_entries[1].controllers, "name=systemd");
    NX_CHECK(!info.v1_self_entries[2].mount_associated);
    NX_CHECK_INT(info.v1_self_entries[2].match, NX_CGROUP_V1_MATCH_NONE);
    NX_CHECK_INT(info.v1_self_entries[2].match_count, 0);
}

static void nx_test_v2_skips_controllers_only_candidate(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2-first-bad", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.v2_mount_count, 2);
    NX_CHECK(info.controllers_inherited);
    NX_CHECK(info.v2_procs_visible);
    NX_CHECK_INT(info.v2_runtime, NX_CGROUP_CAP_ACCESSIBLE);
    /* Candidate /a lacks cgroup.procs; /b must be selected instead. */
    NX_CHECK_STR(info.v2_selected_base, "/b");
    NX_CHECK_INT(info.controller_count, 3);
}

static int nx_write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        (void)fprintf(stderr, "open %s failed: %s\n", path, strerror(errno));
        return -1;
    }
    if (fputs(text, f) == EOF) {
        (void)fprintf(stderr, "write %s failed: %s\n", path, strerror(errno));
        (void)fclose(f);
        return -1;
    }
    if (fclose(f) != 0) {
        (void)fprintf(stderr, "close %s failed: %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

static void nx_test_detect_reports_total_file_truncation(void)
{
    nx_cgroup_info info;
    char root[] = "/tmp/nxcgXXXXXX";
    char self[1024];
    char mounts[1024];
    char line[2048];
    FILE *f;

    NX_CHECK(mkdtemp(root) != NULL);
    (void)snprintf(mounts, sizeof(mounts), "%s/proc", root);
    NX_CHECK_INT(mkdir(mounts, 0700), 0);
    (void)snprintf(self, sizeof(self), "%s/proc/self", root);
    NX_CHECK_INT(mkdir(self, 0700), 0);
    (void)snprintf(line, sizeof(line), "%s/cgroup", self);
    NX_CHECK_INT(nx_write_text(line, "0::/\n"), 0);
    (void)snprintf(line, sizeof(line), "%s/mountinfo", self);
    f = fopen(line, "w");
    NX_CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    for (int i = 0; i < 400; i++) {
        (void)fprintf(f, "268 254 0:26 / /cg%03d rw - cgroup cgroup rw,cpuset\n", i);
    }
    NX_CHECK_INT(fclose(f), 0);

    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK(info.mountinfo_input_truncated);
    NX_CHECK_INT(info.status, NX_STATUS_ERROR);
    NX_CHECK(!info.mounted_v1);

    /* A self file larger than the read buffer must be rejected, not parsed as
     * if its prefix were the complete hierarchy. */
    (void)snprintf(line, sizeof(line), "%s/cgroup", self);
    f = fopen(line, "w");
    NX_CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    for (int i = 0; i < 600; i++) {
        (void)fprintf(f, "12:cpuset:/docker/%03d\n", i);
    }
    NX_CHECK_INT(fclose(f), 0);
    (void)snprintf(line, sizeof(line), "%s/mountinfo", self);
    NX_CHECK_INT(nx_write_text(line, "268 254 0:26 / /cg rw - cgroup2 cgroup2 rw\n"), 0);

    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK(info.self_input_truncated);
    NX_CHECK_INT(info.status, NX_STATUS_ERROR);
    NX_CHECK_INT(info.self_v1_lines, 0);
    (void)unlink(line);
    (void)snprintf(line, sizeof(line), "%s/cgroup", self);
    (void)unlink(line);
    (void)rmdir(self);
    (void)snprintf(mounts, sizeof(mounts), "%s/proc", root);
    (void)rmdir(mounts);
    (void)rmdir(root);
}

static void nx_test_detect_reports_overlong_self_line(void)
{
    nx_cgroup_info info;
    char root[] = "/tmp/nxcgXXXXXX";
    char dir[1024];
    char path[1024];
    char line[2048];
    FILE *f;

    NX_CHECK(mkdtemp(root) != NULL);
    (void)snprintf(path, sizeof(path), "%s/proc", root);
    NX_CHECK_INT(mkdir(path, 0700), 0);
    (void)snprintf(dir, sizeof(dir), "%s/proc/self", root);
    NX_CHECK_INT(mkdir(dir, 0700), 0);
    (void)snprintf(line, sizeof(line), "%s/cgroup", dir);
    f = fopen(line, "w");
    NX_CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    (void)fputc('1', f);
    (void)fputc(':', f);
    for (int i = 0; i < 600; i++) {
        (void)fputc('x', f);
    }
    (void)fputs(":/\n", f);
    NX_CHECK_INT(fclose(f), 0);
    (void)snprintf(line, sizeof(line), "%s/mountinfo", dir);
    NX_CHECK_INT(nx_write_text(line, "268 254 0:26 / /cg rw - cgroup2 cgroup2 rw\n"), 0);

    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK(info.self_line_truncated);
    NX_CHECK_INT(info.status, NX_STATUS_ERROR);
    (void)unlink(line);
    (void)snprintf(line, sizeof(line), "%s/cgroup", dir);
    (void)unlink(line);
    (void)rmdir(dir);
    (void)snprintf(path, sizeof(path), "%s/proc", root);
    (void)rmdir(path);
    (void)rmdir(root);
}

static void nx_test_shared_v2_base_discovery(void)
{
    char bases[4][NX_CGROUP_BASE_STRIDE];
    char root[512];
    size_t count;

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2-multi", nx_fixtures());
    count = nx_cgroup_discover_v2_bases(root, (char *)bases, sizeof(bases[0]), 4);
    NX_CHECK_INT(count, 2);
    NX_CHECK_STR(bases[0], "/missing");
    NX_CHECK_STR(bases[1], "/run/cg");

    (void)snprintf(root, sizeof(root), "%s/cgroup-v1", nx_fixtures());
    count = nx_cgroup_discover_v2_bases(root, (char *)bases, sizeof(bases[0]), 4);
    NX_CHECK_INT(count, 0);
}

static void nx_test_v2_mount_without_unified_self(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/cgroup-v2-noself", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK(info.mounted_v2);
    NX_CHECK(!info.self_declares_v2);
    NX_CHECK(!info.controllers_inherited);
    NX_CHECK(!info.v2_procs_visible);
    NX_CHECK_INT(info.v2_runtime, NX_CGROUP_CAP_UNAVAILABLE);
    NX_CHECK_STR(info.v2_selected_base, "");
}

static void nx_test_detect_missing(void)
{
    nx_cgroup_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_cgroup_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.version, NX_CGROUP_VERSION_UNKNOWN);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK_INT(info.evidence.count > 0, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_parse_self_v2);
    NX_RUN(nx_test_parse_self_v1);
    NX_RUN(nx_test_parse_self_completeness);
    NX_RUN(nx_test_parse_mounts_multiple_and_escaped);
    NX_RUN(nx_test_parse_mounts_rejects_incomplete);
    NX_RUN(nx_test_capacity_and_field_overflow);
    NX_RUN(nx_test_detect_malformed_self);
    NX_RUN(nx_test_capability_names);
    NX_RUN(nx_test_scope_depth);
    NX_RUN(nx_test_detect_fixture_roots);
    NX_RUN(nx_test_detect_v1_without_visible_mount);
    NX_RUN(nx_test_v1_association_uses_controller_and_root);
    NX_RUN(nx_test_v1_relation_and_multiple_matches);
    NX_RUN(nx_test_v2_skips_controllers_only_candidate);
    NX_RUN(nx_test_detect_reports_total_file_truncation);
    NX_RUN(nx_test_detect_reports_overlong_self_line);
    NX_RUN(nx_test_detect_v2_candidates_and_mount_root);
    NX_RUN(nx_test_v2_all_candidates_unusable);
    NX_RUN(nx_test_v2_mount_without_unified_self);
    NX_RUN(nx_test_shared_v2_base_discovery);
    NX_RUN(nx_test_detect_missing);
    NX_TEST_END();
}
