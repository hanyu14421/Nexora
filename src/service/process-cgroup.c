#define _POSIX_C_SOURCE 200809L

#include "process_internal.h"
#include "nexora/environment/cgroup-bases.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define NX_CGROUP_PATH_MAX 300u

struct nx_proc_containment {
    char path[NX_CGROUP_PATH_MAX];
    pid_t pending_pid;
    bool pending;
    struct nx_proc_containment *pending_next;
};

static struct nx_proc_containment *pending_head;
static pid_t (*pending_waitpid)(pid_t, int *, int) = waitpid;
static int (*pending_kill)(pid_t, int) = kill;
static nx_proc_containment_kill_hook containment_kill_hook;

void nx_proc_set_containment_kill_hook(nx_proc_containment_kill_hook hook)
{
    containment_kill_hook = hook;
}

void nx_proc_set_pending_cleanup_hooks(nx_proc_waitpid_fn wait_fn, nx_proc_kill_fn kill_fn)
{
    pending_waitpid = wait_fn != NULL ? wait_fn : waitpid;
    pending_kill = kill_fn != NULL ? kill_fn : kill;
}

static char cgroup_candidates[NX_PROC_CGROUP_MAX_MOUNTS][NX_CGROUP_PATH_MAX];
static char cgroup_override[NX_CGROUP_PATH_MAX];
static size_t cgroup_candidate_count;
static bool cgroup_candidates_ready;
static bool cgroup_override_set;
static unsigned cgroup_sequence;
static nx_proc_cgroup_mkdir_hook mkdir_hook;

void nx_proc_set_cgroup_root(const char *root)
{
    cgroup_override_set = root != NULL;
    cgroup_candidates_ready = false;
    cgroup_candidate_count = 0;
    if (root != NULL) {
        (void)snprintf(cgroup_override, sizeof(cgroup_override), "%s", root);
    } else {
        cgroup_override[0] = '\0';
    }
}

void nx_proc_set_cgroup_mkdir_hook(nx_proc_cgroup_mkdir_hook hook)
{
    mkdir_hook = hook;
}

static void discover_cgroup_candidates(void)
{
    if (cgroup_candidates_ready) {
        return;
    }
    cgroup_candidates_ready = true;
    cgroup_candidate_count = 0;
    if (cgroup_override_set) {
        (void)snprintf(cgroup_candidates[0], sizeof(cgroup_candidates[0]), "%s",
                       cgroup_override);
        cgroup_candidate_count = 1;
        return;
    }
    /* Only unified cgroup v2 has the cgroup.procs/cgroup.kill contract used
     * here. Environment discovery is the single authority for the self path
     * and mount-root mapping; a v1 or hybrid hierarchy returns no candidates
     * and falls back to the cooperative path. */
    cgroup_candidate_count =
        nx_cgroup_discover_v2_bases("/", (char *)cgroup_candidates,
                                    sizeof(cgroup_candidates[0]),
                                    NX_PROC_CGROUP_MAX_MOUNTS);
}

static bool candidate_files_present(const char *base)
{
    char probe[NX_CGROUP_PATH_MAX + 32u];
    int n;

    n = snprintf(probe, sizeof(probe), "%s/cgroup.controllers", base);
    if (n < 0 || (size_t)n >= sizeof(probe) || access(probe, F_OK) != 0) {
        return false;
    }
    n = snprintf(probe, sizeof(probe), "%s/cgroup.procs", base);
    return n >= 0 && (size_t)n < sizeof(probe) && access(probe, F_OK) == 0;
}

static struct nx_proc_containment *create_from_bases(const char *const *bases,
                                                     size_t count,
                                                     bool require_files)
{
    struct nx_proc_containment *containment;

    if (bases == NULL || count == 0) {
        return NULL;
    }
    containment = calloc(1, sizeof(*containment));
    if (containment == NULL) {
        return NULL;
    }
    for (size_t b = 0; b < count; b++) {
        unsigned tries;
        if (bases[b] == NULL || bases[b][0] == '\0' ||
            (require_files && !candidate_files_present(bases[b]))) {
            continue;
        }
        /* A visible mount may still be read-only or not delegated. Probe the
         * actual create operation and continue to the next candidate instead
         * of binding containment to the first existing path. */
        if (mkdir_hook != NULL && !mkdir_hook(bases[b])) {
            continue;
        }
        for (tries = 0; tries < 8u; tries++) {
            int n = snprintf(containment->path, sizeof(containment->path),
                             "%s/nx-%ld-%u", bases[b], (long)getpid(),
                             cgroup_sequence++);
            if (n < 0 || (size_t)n >= sizeof(containment->path)) {
                break;
            }
            if (mkdir(containment->path, 0755) == 0) {
                return containment;
            }
            if (errno != EEXIST) {
                break;
            }
        }
    }
    free(containment);
    return NULL;
}

struct nx_proc_containment *nx_proc_containment_create_from_bases(
    const char *const *bases, size_t count)
{
    return create_from_bases(bases, count, true);
}

struct nx_proc_containment *nx_proc_containment_create(void)
{
    const char *bases[NX_PROC_CGROUP_MAX_MOUNTS];
    size_t i;

    discover_cgroup_candidates();
    for (i = 0; i < cgroup_candidate_count; i++) {
        bases[i] = cgroup_candidates[i];
    }
    return create_from_bases(bases, cgroup_candidate_count,
                             !cgroup_override_set);
}

const char *nx_proc_containment_path(const struct nx_proc_containment *containment)
{
    return containment == NULL ? NULL : containment->path;
}

nx_error nx_proc_containment_attach(struct nx_proc_containment *containment, pid_t pid)
{
    char path[NX_CGROUP_PATH_MAX + 16];
    char text[32];
    size_t len;
    ssize_t written;
    int fd;

    if (containment == NULL || pid <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (snprintf(path, sizeof(path), "%s/cgroup.procs", containment->path) >=
        (int)sizeof(path)) {
        return NX_ERR_IO;
    }
    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return NX_ERR_IO;
    }
    len = (size_t)snprintf(text, sizeof(text), "%ld", (long)pid);
    do {
        written = write(fd, text, len);
    } while (written < 0 && errno == EINTR);
    (void)close(fd);
    return written == (ssize_t)len ? NX_OK : NX_ERR_IO;
}

static nx_proc_group_quiescence member_file_state(const char *path,
                                                  const char *file, pid_t exclude)
{
    char members[NX_CGROUP_PATH_MAX + 32];
    FILE *f;
    char line[64];
    bool read_error = false;

    if (snprintf(members, sizeof(members), "%s/%s", path, file) >=
        (int)sizeof(members)) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    f = fopen(members, "r");
    if (f == NULL) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    for (;;) {
        long pid;
        char *end = NULL;

        errno = 0;
        if (fgets(line, sizeof(line), f) == NULL) {
            if (ferror(f) != 0 || errno != 0) {
                read_error = true;
            }
            break;
        }
        errno = 0;
        pid = strtol(line, &end, 10);
        if (errno != 0 || end == line || pid <= 0) {
            read_error = true;
            break;
        }
        if (pid != (long)exclude) {
            (void)fclose(f);
            return NX_PROC_GROUP_LIVE;
        }
    }
    (void)fclose(f);
    return read_error ? NX_PROC_GROUP_UNKNOWN : NX_PROC_GROUP_EMPTY_KERNEL;
}

static nx_proc_group_quiescence direct_members_state(const char *path, pid_t exclude)
{
    nx_proc_group_quiescence state;

    /* cgroup.procs lists thread-group leaders only. cgroup.threads is needed
     * so a live thread cannot hide behind an exited/reaped leader's TGID. */
    state = member_file_state(path, "cgroup.procs", exclude);
    if (state != NX_PROC_GROUP_EMPTY_KERNEL) {
        return state;
    }
    return member_file_state(path, "cgroup.threads", exclude);
}

/* -1 means an unreadable/malformed cgroup.events, 0/1 is populated. */
static int cgroup_populated(const char *path)
{
    char events[NX_CGROUP_PATH_MAX + 16];
    FILE *f;
    char line[64];
    int value;
    bool found = false;

    if (snprintf(events, sizeof(events), "%s/cgroup.events", path) >=
        (int)sizeof(events)) {
        return -1;
    }
    f = fopen(events, "r");
    if (f == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        if (sscanf(line, "populated %d", &value) == 1) {
            found = true;
            break;
        }
    }
    (void)fclose(f);
    if (!found) {
        return -1;
    }
    if (value != 0 && value != 1) {
        return -1;
    }
    return value;
}

static nx_proc_group_quiescence subtree_state(const char *path, pid_t exclude,
                                               unsigned depth)
{
    nx_proc_group_quiescence direct;
    int populated;
    DIR *dir;
    struct dirent *entry;
    bool unknown = false;

    if (depth > 8u) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    populated = cgroup_populated(path);
    if (populated < 0) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    if (populated == 1) {
        /* cgroup.events populated 1 means the cgroup or a descendant still
         * contains live processes. It must never lead to an empty result. */
        return NX_PROC_GROUP_UNKNOWN;
    }
    direct = direct_members_state(path, exclude);
    if (direct != NX_PROC_GROUP_EMPTY_KERNEL) {
        return direct;
    }
    /* Only populated 0 permits the subtree walk to continue. Enumerate child
     * cgroups even in this case so an inconsistent parent-level 0 cannot hide
     * a populated descendant. */
    dir = opendir(path);
    if (dir == NULL) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    while (!unknown) {
        char child[NX_CGROUP_PATH_MAX + 16];
        struct stat st;
        int n;

        errno = 0;
        entry = readdir(dir);
        if (entry == NULL) {
            if (errno != 0) {
                unknown = true;
            }
            break;
        }
        if (entry->d_name[0] == '.') {
            continue;
        }
        n = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(child)) {
            unknown = true;
            break;
        }
        if (stat(child, &st) != 0) {
            unknown = true;
            break;
        }
        if (!S_ISDIR(st.st_mode)) {
            continue;
        }
        if (subtree_state(child, exclude, depth + 1u) !=
            NX_PROC_GROUP_EMPTY_KERNEL) {
            unknown = true;
        }
    }
    (void)closedir(dir);
    return unknown ? NX_PROC_GROUP_UNKNOWN : NX_PROC_GROUP_EMPTY_KERNEL;
}

static nx_error remove_subtree(const char *path, unsigned depth)
{
    DIR *dir;
    struct dirent *entry;
    nx_error err = NX_OK;

    if (depth > 8u) {
        return NX_ERR_IO;
    }
    dir = opendir(path);
    if (dir == NULL) {
        return errno == ENOENT ? NX_OK : NX_ERR_IO;
    }
    for (;;) {
        char child[NX_CGROUP_PATH_MAX + 16];
        struct stat st;
        int n;

        errno = 0;
        entry = readdir(dir);
        if (entry == NULL) {
            if (errno != 0) {
                err = NX_ERR_IO;
            }
            break;
        }
        if (entry->d_name[0] == '.') {
            continue;
        }
        n = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(child) || stat(child, &st) != 0) {
            err = NX_ERR_IO;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            err = remove_subtree(child, depth + 1u);
            if (err != NX_OK) {
                break;
            }
        }
    }
    (void)closedir(dir);
    if (err != NX_OK) {
        return err;
    }
    if (rmdir(path) == 0 || errno == ENOENT) {
        return NX_OK;
    }
    return NX_ERR_IO;
}

void nx_proc_containment_retain(struct nx_proc_containment *containment, pid_t pid)
{
    if (containment == NULL || containment->pending) {
        return;
    }
    containment->pending = true;
    containment->pending_pid = pid > 0 ? pid : 0;
    containment->pending_next = pending_head;
    pending_head = containment;
}

/* A spawn can be aborted before any private containment exists (for example an
 * explicit RunInCgroup placement). The leader may outlive the bounded abort
 * reap, so retain the PID alone and let the Manager poll finish SIGKILL/reap.
 * The record carries an empty path, which distinguishes it from a cgroup
 * cleanup record. */
nx_error nx_proc_pending_child_retain(pid_t pid)
{
    struct nx_proc_containment *record;

    if (pid <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    record = calloc(1, sizeof(*record));
    if (record == NULL) {
        return NX_ERR_INTERNAL;
    }
    record->pending = true;
    record->pending_pid = pid;
    record->pending_next = pending_head;
    pending_head = record;
    return NX_OK;
}

static bool pending_signal_child(pid_t pid, nx_error *result)
{
    int kr;
    int kd;

    do {
        kr = pending_kill(-pid, SIGKILL);
    } while (kr < 0 && errno == EINTR);
    if (kr == 0) {
        return true;
    }
    /* The child may have failed setpgid before abort. It is still our unreaped
     * child, so a direct PID signal cannot hit a recycled process. */
    do {
        kd = pending_kill(pid, SIGKILL);
    } while (kd < 0 && errno == EINTR);
    if (kd == 0 || (kd < 0 && errno == ESRCH)) {
        return true;
    }
    *result = NX_ERR_IO;
    return false;
}

size_t nx_proc_pending_cleanup_count(void)
{
    size_t count = 0;
    for (struct nx_proc_containment *c = pending_head; c != NULL; c = c->pending_next) {
        count++;
    }
    return count;
}

nx_error nx_proc_pending_cleanup_step(void)
{
    struct nx_proc_containment **link = &pending_head;
    nx_error result = NX_OK;

    while (*link != NULL) {
        struct nx_proc_containment *c = *link;
        bool ready = true;

        if (c->pending_pid > 0) {
            int status = 0;
            pid_t r = pending_waitpid(c->pending_pid, &status, WNOHANG);
            if (r == c->pending_pid || (r < 0 && errno == ECHILD)) {
                c->pending_pid = 0;
            } else {
                ready = false;
                if (r == 0) {
                    (void)pending_signal_child(c->pending_pid, &result);
                } else if (errno != EINTR) {
                    result = NX_ERR_IO;
                }
            }
        }
        if (ready) {
            struct nx_proc_containment *next = c->pending_next;
            if (c->path[0] == '\0') {
                /* Orphan leader record: waitpid confirmed it is gone. */
                free(c);
                *link = next;
                continue;
            }
            (void)nx_proc_containment_kill(c);
            if (nx_proc_containment_destroy(c) == NX_OK) {
                *link = next;
                continue;
            }
            result = NX_ERR_IO;
        }
        link = &c->pending_next;
    }
    return result;
}

nx_error nx_proc_containment_destroy(struct nx_proc_containment *containment)
{
    if (containment == NULL) {
        return NX_OK;
    }
    if (containment->path[0] != '\0' &&
        remove_subtree(containment->path, 0) != NX_OK) {
        return NX_ERR_IO;
    }
    free(containment);
    return NX_OK;
}

nx_proc_group_quiescence nx_proc_containment_state(
    const struct nx_proc_containment *containment, pid_t exclude)
{
    nx_proc_group_quiescence state;

    if (containment == NULL || containment->path[0] == '\0') {
        return NX_PROC_GROUP_UNKNOWN;
    }
    state = subtree_state(containment->path, exclude, 0);
    /* Membership is not enforced against a same-UID service that can write
     * an ancestor/sibling cgroup.procs. An empty subtree is therefore useful
     * cooperative evidence, not a kernel guarantee. */
    return state == NX_PROC_GROUP_EMPTY_KERNEL ? NX_PROC_GROUP_EMPTY_BEST_EFFORT
                                               : state;
}

nx_error nx_proc_containment_kill(struct nx_proc_containment *containment)
{
    char path[NX_CGROUP_PATH_MAX + 16];
    int fd;
    ssize_t written;

    if (containment == NULL || containment->path[0] == '\0') {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (containment_kill_hook != NULL) {
        return containment_kill_hook();
    }
    if (snprintf(path, sizeof(path), "%s/cgroup.kill", containment->path) >=
        (int)sizeof(path)) {
        return NX_ERR_IO;
    }
    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return NX_ERR_IO;
    }
    do {
        written = write(fd, "1", 1);
    } while (written < 0 && errno == EINTR);
    if (written != 1) {
        (void)close(fd);
        return NX_ERR_IO;
    }
    (void)close(fd);
    return NX_OK;
}
