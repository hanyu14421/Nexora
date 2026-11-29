#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/mount.h"

#include <errno.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/vfs.h>
#include <unistd.h>

#ifndef PROC_SUPER_MAGIC
#define PROC_SUPER_MAGIC 0x9fa0
#endif
#ifndef SYSFS_MAGIC
#define SYSFS_MAGIC 0x62656572
#endif
#ifndef DEVTMPFS_MAGIC
#define DEVTMPFS_MAGIC 0x1cd1
#endif
#ifndef TMPFS_MAGIC
#define TMPFS_MAGIC 0x01021994
#endif

static const nx_pid1_mount_spec early_mounts[] = {
    {"/proc", "proc", "proc", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL, true},
    {"/sys", "sysfs", "sysfs", MS_NOSUID | MS_NOEXEC | MS_NODEV, NULL, true},
    {"/dev", "devtmpfs", "devtmpfs", MS_NOSUID, "mode=0755", true},
    {"/run", "tmpfs", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755", false},
};

const nx_pid1_mount_spec *nx_pid1_early_mounts(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(early_mounts) / sizeof(early_mounts[0]);
    }
    return early_mounts;
}

static bool type_is(const char *target, unsigned long wanted)
{
    struct statfs st;

    if (statfs(target, &st) != 0) {
        return false;
    }
    return (unsigned long)st.f_type == wanted;
}

static bool already_mounted(const nx_pid1_mount_spec *spec)
{
    if (strcmp(spec->target, "/dev") == 0) {
        return type_is(spec->target, DEVTMPFS_MAGIC) ||
               type_is(spec->target, TMPFS_MAGIC);
    }
    if (strcmp(spec->target, "/proc") == 0) {
        return type_is(spec->target, PROC_SUPER_MAGIC);
    }
    if (strcmp(spec->target, "/sys") == 0) {
        return type_is(spec->target, SYSFS_MAGIC);
    }
    if (strcmp(spec->target, "/run") == 0) {
        return type_is(spec->target, TMPFS_MAGIC);
    }
    return false;
}

static nx_error ensure_directory(const char *path, unsigned mode)
{
    struct stat st;

    if (mkdir(path, mode) == 0) {
        return NX_OK;
    }
    if (errno != EEXIST) {
        return (errno == EACCES || errno == EPERM) ? NX_ERR_PERMISSION : NX_ERR_IO;
    }
    if (lstat(path, &st) != 0) {
        return (errno == EACCES || errno == EPERM) ? NX_ERR_PERMISSION : NX_ERR_IO;
    }
    /* Mounting onto a symlink would escape the fixed early-mount targets. */
    if (!S_ISDIR(st.st_mode)) {
        return NX_ERR_IO;
    }
    return NX_OK;
}

static int do_mount(const nx_pid1_mount_spec *spec)
{
    return mount(spec->source, spec->target, spec->fstype, spec->flags, spec->data);
}

static bool devtmpfs_fallback(const nx_pid1_mount_spec *spec)
{
    if (strcmp(spec->target, "/dev") != 0 || strcmp(spec->fstype, "devtmpfs") != 0) {
        return false;
    }
    return mount("tmpfs", "/dev", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") == 0;
}

nx_error nx_pid1_mount_early(nx_pid1_console *console)
{
    size_t count = 0;
    const nx_pid1_mount_spec *plan = nx_pid1_early_mounts(&count);
    size_t i;

    for (i = 0; i < count; i++) {
        const nx_pid1_mount_spec *spec = &plan[i];
        nx_error dir_error;
        int rc;
        int saved_errno;

        if (already_mounted(spec)) {
            nx_pid1_console_write(console, "[early] %s already mounted (%s)\n", spec->target,
                                  spec->fstype);
            continue;
        }
        dir_error = ensure_directory(spec->target, strcmp(spec->target, "/dev") == 0 ? 0755 : 0555);
        if (dir_error != NX_OK) {
            nx_pid1_console_write(console, "[early] %s: cannot create mountpoint: %s\n",
                                  spec->target,
                                  dir_error == NX_ERR_PERMISSION ? "permission denied"
                                                                  : "I/O error");
            if (spec->required) {
                return dir_error;
            }
            continue;
        }
        errno = 0;
        rc = do_mount(spec);
        saved_errno = errno;
        if (rc != 0 && (saved_errno == EBUSY || already_mounted(spec))) {
            nx_pid1_console_write(console, "[early] %s already mounted (%s)\n", spec->target,
                                  spec->fstype);
            continue;
        }
        if (rc != 0 &&
            (saved_errno == EPERM || saved_errno == EACCES || saved_errno == ENODEV ||
             saved_errno == EINVAL) &&
            devtmpfs_fallback(spec)) {
            nx_pid1_console_write(console,
                                  "[early] %s mounted as tmpfs fallback "
                                  "(devtmpfs unavailable)\n",
                                  spec->target);
            continue;
        }
        if (rc != 0) {
            nx_pid1_console_write(console, "[early] %s mount failed: %s%s\n", spec->target,
                                  strerror(saved_errno), spec->required ? "" : " (optional)");
            if (spec->required) {
                return (saved_errno == EPERM || saved_errno == EACCES) ? NX_ERR_PERMISSION
                                                                       : NX_ERR_IO;
            }
            continue;
        }
        nx_pid1_console_write(console, "[early] %s mounted (%s)\n", spec->target, spec->fstype);
    }
    return NX_OK;
}
