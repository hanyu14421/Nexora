#ifndef NEXORA_SERVICE_PROCESS_INTERNAL_H
#define NEXORA_SERVICE_PROCESS_INTERNAL_H


#include "nexora/service/process.h"

typedef enum {
    NX_PROC_SCAN_MEMBER = 0,
    NX_PROC_SCAN_EMPTY,
    NX_PROC_SCAN_UNKNOWN
} nx_proc_group_scan;

typedef nx_proc_group_scan (*nx_proc_scan_hook)(pid_t pgid, pid_t exclude);
void nx_proc_set_spawn_child_delay_ms(unsigned delay_ms);

/* Test seam: production leaves this NULL. It injects member/empty/unknown
 * observations without racing the kernel's /proc view. */
void nx_proc_set_scan_hook(nx_proc_scan_hook hook);

/* Test seam: invoked after each real fallback scan, before the next pass.
 * It lets a test create a real member in the group after the scanner has
 * passed its PID slot, exercising kernel process creation plus /proc
 * enumeration rather than only an injected return value. */
typedef void (*nx_proc_scan_observer)(pid_t pgid, pid_t exclude,
                                      nx_proc_group_scan result, unsigned pass);
void nx_proc_set_scan_observer(nx_proc_scan_observer observer);

/* Test seam: used only by test_exec_stop_cleanup to inject containment
 * destruction failure. Private internal interface, not a production API. */
typedef nx_error (*nx_proc_cleanup_hook)(void);
void nx_proc_set_cleanup_hook(nx_proc_cleanup_hook hook);

/* Test seam: NULL restores auto-detection; an empty string disables cgroup
 * containment so fallback tests are deterministic on hosts where the
 * hierarchy happens to be writable. */
void nx_proc_set_cgroup_root(const char *root);

/* dinit-compatible "run-in-cgroup": write the child's own PID into an
 * existing cgroup.procs. It never creates/removes a cgroup and never tracks
 * it for quiescence. */
nx_error nx_proc_enter_cgroup(const char *path);
void nx_proc_set_run_in_cgroup_test_root(const char *root);

/* Mount-root mapping is provided by the shared environment discovery API
 * (nexora/environment/cgroup-bases.h); the service layer no longer interprets
 * /proc/self/mountinfo independently. */
#define NX_PROC_CGROUP_MAX_MOUNTS 16

/* Test seam: production leaves NULL. Returning false simulates a mount that
 * cannot create its private subtree (read-only, not delegated, EACCES). */
typedef bool (*nx_proc_cgroup_mkdir_hook)(const char *base);
void nx_proc_set_cgroup_mkdir_hook(nx_proc_cgroup_mkdir_hook hook);

/* Create containment under the first usable candidate. Exposed so tests can
 * supply ordered candidate bases without depending on the live host. */
struct nx_proc_containment *nx_proc_containment_create_from_bases(
    const char *const *bases, size_t count);

/* Retain an unreachable containment for retry instead of dropping the only
 * pointer when cleanup cannot be confirmed. The manager poll calls step(). */
typedef pid_t (*nx_proc_waitpid_fn)(pid_t, int *, int);
typedef int (*nx_proc_kill_fn)(pid_t, int);
void nx_proc_set_pending_cleanup_hooks(nx_proc_waitpid_fn wait_fn, nx_proc_kill_fn kill_fn);

void nx_proc_containment_retain(struct nx_proc_containment *containment, pid_t pid);
nx_error nx_proc_pending_child_retain(pid_t pid);
nx_error nx_proc_pending_cleanup_step(void);
void nx_proc_destroy_or_retain(pid_t pid, struct nx_proc_containment *containment);
nx_error nx_proc_abort_spawn_child(pid_t pid, struct nx_proc_containment *containment);
void nx_proc_set_spawn_abort_kill_hooks(nx_proc_kill_fn group_kill,
                                        nx_proc_kill_fn child_kill);
void nx_proc_set_spawn_abort_wait_hook(nx_proc_waitpid_fn wait_fn);
typedef nx_error (*nx_proc_containment_kill_hook)(void);
void nx_proc_set_containment_kill_hook(nx_proc_containment_kill_hook hook);
nx_error nx_proc_spawn_internal(const char *command, nx_proc *proc, unsigned timeout_ms,
                                const nx_fd_plan *plan, int stdout_fd, int stderr_fd,
                                const char *run_in_cgroup,
                                const nx_proc_spawn_options *options);
nx_error nx_proc_apply_options(const nx_proc_spawn_options *options);
size_t nx_proc_pending_cleanup_count(void);

struct nx_proc_containment *nx_proc_containment_create(void);
const char *nx_proc_containment_path(const struct nx_proc_containment *containment);
nx_error nx_proc_containment_attach(struct nx_proc_containment *containment, pid_t pid);
/* Remove the private subtree only when it is empty. On failure the
 * containment object is retained so the caller can keep supervising/retry;
 * it must not be freed or its path lost. */
nx_error nx_proc_containment_destroy(struct nx_proc_containment *containment);
nx_proc_group_quiescence nx_proc_containment_state(
    const struct nx_proc_containment *containment, pid_t exclude);
nx_error nx_proc_containment_kill(struct nx_proc_containment *containment);

#endif
