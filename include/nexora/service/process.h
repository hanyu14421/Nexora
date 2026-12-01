/* Child process supervision primitives.
 *
 * The supervisor owns process creation, signal delivery and reaping. It does
 * not know about services or states; the lifecycle engine maps exit results
 * onto the state machine.
 *
 * Every child is started in its own process group so that stop requests can
 * signal the whole tree the service created, not just the shell leader.
 * Where a writable cgroup v2 hierarchy is available, it is placed in a private
 * per-service cgroup before exec. This is cooperative containment, not an
 * authoritative kernel membership boundary: a same-UID service that can write
 * an ancestor or sibling cgroup can migrate itself and its children out.
 * With an explicit dinit-compatible run-in-cgroup path, the child is instead
 * written into an already existing cgroup.procs; that path is not created,
 * removed, tracked or used for subtree kill.
 */
#ifndef NEXORA_SERVICE_PROCESS_H
#define NEXORA_SERVICE_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "nexora/common/activation.h"
#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_PROC_FD_MAX 8
#define NX_PROC_ENV_MAX 20
#define NX_PROC_CWD_MAX 256

/* Execution context applied in the child after fork and before exec.
 * environment entries are literal KEY=VALUE strings; the manager inherits
 * its own environment first and applies these overrides on top. Activation
 * variables (LISTEN_FDS/LISTEN_FDNAMES/LISTEN_PID) are owned by the fd plan
 * and cannot be overridden here. */
typedef struct {
    const char *environment[NX_PROC_ENV_MAX];
    size_t environment_count;
    const char *working_directory; /* NULL or empty: inherit cwd */
    bool working_directory_optional; /* tolerate ENOENT and keep inherited cwd */
    bool has_umask;
    unsigned umask;
} nx_proc_spawn_options;

struct nx_proc_containment;

typedef enum {
    NX_PROC_GROUP_LIVE = 0,
    /* No member remains in the service's private cgroup subtree. On a
     * writable cgroup v2 hierarchy this is cooperative containment evidence;
     * a same-UID service can still migrate members out, so this is not an
     * unconditional proof that no further member can be created. */
    NX_PROC_GROUP_EMPTY_KERNEL,
    /* No member was observed by two complete /proc passes, but /proc is not
     * an atomic snapshot. This is the cooperative-service fallback only; it
     * is not a race-safe proof against a concurrent fork. */
    NX_PROC_GROUP_EMPTY_BEST_EFFORT,
    /* A member or an incomplete observation exists. Supervision and owned
     * resources must be retained. */
    NX_PROC_GROUP_UNKNOWN
} nx_proc_group_quiescence;

typedef struct {
    pid_t pid;
    bool active;
    bool exited;
    bool reaped;
    bool identity_lost;
    bool signaled;
    /* Consecutive process-group SIGKILL failures for the current stop. This
     * bounds a permanently failing signal path; reset by nx_proc_init(). */
    unsigned group_kill_attempts;
    int code;   /* valid when exited && !signaled */
    int signal; /* valid when signaled */
    /* Private containment record. NULL means the per-service cgroup was
     * unavailable and the manager is using the cooperative fallback. */
    struct nx_proc_containment *containment;
} nx_proc;

void nx_proc_init(nx_proc *proc);

/* Run `command` in a new process group. Ordinary commands use /bin/sh -c;
 * Exec prefixes '@', ':', '+', '!' and '!!' are parsed before execution.
 * '@' switches to direct exec with a custom argv[0]. */
/* Embedding contract: Nexora tracks children by exact PID and prefers a
 * waitable SIGCHLD disposition. If the host uses SIG_IGN/SA_NOCLDWAIT or a
 * broad waitpid(-1), an ECHILD leader is treated as lost identity, never as
 * confirmed group exit: supervision is retained and signals are refused. */
nx_error nx_proc_spawn(const char *command, nx_proc *proc, unsigned timeout_ms);

/* Same as nx_proc_spawn(), with an explicit execution context. Used for the
 * control commands (ExecStop/ExecReload) so Environment=, WorkingDirectory=
 * and Umask= apply consistently to every Exec* command, not only ExecStart. */
nx_error nx_proc_spawn_with_options(const char *command, nx_proc *proc, unsigned timeout_ms,
                                    const nx_proc_spawn_options *options);

/* Spawn with a resolved activation plan. This is the only path that maps
 * activation descriptors into the child; systemd and s6 differ only in the
 * plan produced by nx_fd_plan_from_packet(). LISTEN_PID is deliberately not
 * set: ExecStart runs through /bin/sh, and the process that finally reads the
 * fds may be the shell's child, so a PID check would reject valid handoffs.
 * log_fd >= 0 redirects stdout/stderr; < 0 inherits the manager's stdio. */
nx_error nx_proc_spawn_plan(const char *command, nx_proc *proc, unsigned timeout_ms,
                            const nx_fd_plan *plan, int log_fd);

/* dinit-compatible limited placement: when run_in_cgroup is non-empty, write
 * the child PID into an already existing cgroup.procs and skip automatic
 * private containment. An absolute path is a membership path mapped through
 * the shared mountinfo discovery (controller-prefixed on v1); a relative path
 * is resolved against the manager's own cgroup and is allowed only on a single
 * hierarchy. Ambiguous and incomplete discovery fails. No cgroup is created,
 * removed or tracked. */
nx_error nx_proc_spawn_plan_cgroup(const char *command, nx_proc *proc, unsigned timeout_ms,
                                   const nx_fd_plan *plan, int log_fd,
                                   const char *run_in_cgroup);

/* Spawn with a full execution context. options==NULL keeps the historical
 * inherit-only behavior. Any context failure is reported through the exec
 * handshake, so a failed chdir/setenv never produces a RUNNING service. */
nx_error nx_proc_spawn_plan_options(const char *command, nx_proc *proc, unsigned timeout_ms,
                                    const nx_fd_plan *plan, int log_fd,
                                    const char *run_in_cgroup,
                                    const nx_proc_spawn_options *options);

/* Resolved plan plus separate stdout/stderr sinks. Passing the same descriptor
 * for both is equivalent to nx_proc_spawn_plan_options(); -1 inherits the
 * manager's descriptor. Both descriptors are closed in the child after dup2. */
nx_error nx_proc_spawn_plan_streams(const char *command, nx_proc *proc, unsigned timeout_ms,
                                    const nx_fd_plan *plan, int stdout_fd, int stderr_fd,
                                    const char *run_in_cgroup,
                                    const nx_proc_spawn_options *options);

/* Observe this exact pid without reaping it. Returns true on the first exit
 * observation; the leader stays a zombie so its PGID cannot be recycled until
 * nx_proc_reap() runs after the managed group is confirmed gone. */
bool nx_proc_poll(nx_proc *proc);

/* Reap the observed leader after the group is confirmed gone. Safe to call
 * only after nx_proc_poll() reported exit. If the leader was already reaped
 * by the host (ECHILD), identity_lost is set instead of pretending that this
 * call confirmed the group exit. Reaping also removes the private cgroup once
 * it is empty; a still-populated containment is retained. */
void nx_proc_reap(nx_proc *proc);

/* Send a signal to the service's process group. ESRCH is treated as success:
 * the process is already gone, which is what the caller wants. A normally
 * reaped process or one whose leader was reaped externally has no signal-safe
 * identity and is never signaled. */
nx_error nx_proc_signal(nx_proc *proc, int sig);

/* Classify whether the managed process group is gone.
 *
 * With a writable cgroup v2 hierarchy, each service is placed in a private
 * cgroup before exec. An empty subtree (or only the pinned zombie leader) is
 * cooperative evidence that no member remains, but it does not prevent a
 * same-UID service from migrating into an ancestor or sibling cgroup. Without
 * that containment, two complete /proc
 * passes are a cooperative-service fallback only; UNKNOWN is returned for
 * any live member or incomplete observation, and callers must not release
 * supervision on it. */
nx_proc_group_quiescence nx_proc_group_state(const nx_proc *proc);

/* True while the group must be treated as alive. UNKNOWN is conservatively
 * alive. Only an empty contained subtree or the explicit best-effort
 * fallback returns false. */
bool nx_proc_group_alive(const nx_proc *proc);

const char *nx_proc_exit_description(const nx_proc *proc, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_PROCESS_H */
