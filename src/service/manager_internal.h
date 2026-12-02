/* Internal helpers shared by manager.c and manager-stop.c. Not public API. */
#ifndef NEXORA_SERVICE_MANAGER_INTERNAL_H
#define NEXORA_SERVICE_MANAGER_INTERNAL_H

#include "nexora/service/dependency.h"
#include "nexora/service/manager.h"

nx_instance *nx_mgr_free_instance_slot(nx_manager *mgr);
int nx_mgr_connection_limit_reason(const nx_manager *mgr, const char *service,
                                   const nx_activation_packet *packet, unsigned limit);

uint64_t nx_mgr_now_ms(void);
void nx_mgr_set_reason(nx_service *svc, const char *reason);
bool nx_mgr_set_state(nx_service *svc, nx_service_state to, const char *reason);
void nx_mgr_emit_state_event(nx_service *svc, nx_service_state from, nx_service_state to,
                             const char *reason);
void nx_mgr_emit_operation(nx_manager *mgr, nx_event_type type, const char *unit,
                           nx_error result, const char *message);
bool nx_mgr_set_instance_state(nx_manager *mgr, nx_instance *inst, nx_service_state to,
                               const char *reason);
bool nx_mgr_set_instance_state_from(nx_manager *mgr, nx_instance *inst, nx_service_state to,
                                    uint64_t now, const char *reason);
void nx_mgr_emit_custom(nx_manager *mgr, nx_event_type type, const char *module,
                        const char *unit, nx_error result, const char *message, int pid);
void nx_mgr_set_release(const nx_manager *mgr, const char *name);
void nx_mgr_release_unused_dependencies(nx_manager *mgr, const char *name, bool *visited);
void nx_mgr_release_after_failed_start(nx_manager *mgr, const char *name);
nx_error nx_mgr_stop_with_release(nx_manager *mgr, const char *name, bool release);
nx_error nx_mgr_stop_with_release_async(nx_manager *mgr, const char *name, bool release);
nx_error nx_mgr_stop_step(nx_manager *mgr, nx_service *svc, bool *done);

void nx_mgr_jobs_init(nx_manager *mgr);
unsigned nx_mgr_jobs_step(nx_manager *mgr);
size_t nx_mgr_jobs_active(const nx_manager *mgr);
bool nx_mgr_stop_conflicts_async(nx_manager *mgr, const nx_start_plan *plan);
unsigned nx_mgr_pending_starts_step(nx_manager *mgr);
void nx_mgr_close_instance(nx_manager *mgr, nx_instance *inst);

nx_error nx_mgr_enqueue_start_plan(nx_manager *mgr, const nx_start_plan *plan,
                                   const char *target, bool require_target,
                                   uint64_t *job_id_out);
/* Job terminal callback for the Timer request ledger. Called before a done
 * job slot is released so accepted tokens keep a durable result copy. */
nx_timer_producer_record *nx_mgr_token_find_producer(nx_manager *mgr, uint64_t id);
nx_start_request_record *nx_mgr_token_find_request(nx_manager *mgr,
                                                   const nx_start_request_token *token);
bool nx_mgr_token_retire_sequence(nx_timer_producer_record *prod, uint64_t seq);
void nx_mgr_token_fill_result(nx_start_request_result *out,
                              const nx_start_request_token *token, uint64_t job_id,
                              nx_start_disposition disposition, nx_error error);
void nx_mgr_token_summary_inc(uint64_t *value);
void nx_mgr_token_drain_abandoned_blocked(nx_manager *mgr, nx_timer_producer_record *prod);
void nx_mgr_tokens_job_terminal(nx_manager *mgr, uint64_t job_id, nx_error result);
/* Final manager teardown only: close every producer generation and invalidate
 * outstanding tokens. Never call from a normal Timer stop. */
void nx_mgr_close_all_timer_producers_for_shutdown(nx_manager *mgr);
nx_error nx_mgr_enqueue_stop(nx_manager *mgr, const char *name, bool release);
nx_error nx_mgr_wait_jobs(nx_manager *mgr, unsigned timeout_ms);
nx_error nx_mgr_wait_service_jobs(nx_manager *mgr, const char *name, unsigned timeout_ms,
                                  uint64_t baseline_job_id);
uint64_t nx_mgr_job_budget_ms(const nx_manager *mgr, const nx_job *job);
bool nx_mgr_job_covers_service(const nx_job *job, size_t service_index);
uint64_t nx_mgr_active_job_budget_ms(const nx_manager *mgr);
uint64_t nx_mgr_service_job_budget_ms(const nx_manager *mgr, size_t service_index);
bool nx_mgr_job_covers(const nx_manager *mgr, size_t service_index);
bool nx_mgr_start_job_covers(const nx_manager *mgr, size_t service_index);
nx_service *nx_mgr_find_service(nx_manager *mgr, const char *name);
bool nx_mgr_list_contains(const char *list, size_t count, const char *name);
void nx_mgr_handle_exit(nx_manager *mgr, nx_service *svc);
typedef nx_error (*nx_mgr_exec_stop_kill_hook)(nx_proc *proc);
void nx_mgr_set_exec_stop_kill_hook(nx_mgr_exec_stop_kill_hook hook);
bool nx_mgr_exec_stop_step(nx_service *svc);
bool nx_mgr_reload_step(nx_service *svc);
typedef bool (*nx_mgr_reload_reap_hook)(void);
void nx_mgr_set_reload_reap_hook(nx_mgr_reload_reap_hook hook);
void nx_mgr_propagate_failure(nx_manager *mgr, const nx_service *failed);
bool nx_mgr_unit_conflicts(const nx_unit *a, const nx_unit *b);
nx_error nx_mgr_stop_conflicts(nx_manager *mgr, const nx_start_plan *plan);
void nx_mgr_clear_activation(nx_service *svc);
nx_error nx_mgr_start_unit(nx_manager *mgr, nx_service *svc);
bool nx_mgr_required_dep_unavailable(const nx_manager *mgr, const nx_unit *unit,
                                     char *dep_name, size_t cap);
nx_error nx_mgr_run_plan(nx_manager *mgr, const nx_start_plan *plan, size_t service_count,
                         const char *target, bool require_target, unsigned *failed);
nx_error nx_mgr_start_dependency_closure_for(nx_manager *mgr, const nx_unit *overlay,
                                             nx_instance *lease_owner);
void nx_mgr_acquire_instance_leases(nx_manager *mgr, nx_instance *inst,
                                    const nx_start_plan *plan, size_t service_count);
void nx_mgr_release_instance_leases(nx_manager *mgr, nx_instance *inst);
bool nx_mgr_dependency_needed(const nx_manager *mgr, const nx_service *dep);

/* Structured stdout/stderr capture. The manager drains nonblocking pipe read
 * ends during poll and emits one `service-output` record per complete line. */
void nx_output_init(nx_service_output *out);
bool nx_output_enabled(const nx_manager *mgr);
nx_error nx_output_open(nx_service_output *out, int raw_fd, int *child_stdout,
                        int *child_stderr, pid_t pid);
void nx_output_close(nx_service_output *out);
unsigned nx_output_drain(nx_manager *mgr, nx_service_output *out,
                         const char *module, const char *unit, size_t budget);
unsigned nx_output_flush(nx_manager *mgr, nx_service_output *out,
                         const char *module, const char *unit, size_t max_bytes);
void nx_mgr_drain_outputs(nx_manager *mgr);
void nx_output_set_flush_grace_ms(unsigned ms);
void nx_output_abandon(nx_manager *mgr, nx_service_output *out,
                       const char *module, const char *unit, const char *message);
void nx_mgr_close_outputs(nx_manager *mgr);
nx_error nx_mgr_stop_conflicts_units(nx_manager *mgr, const nx_unit *units, size_t count,
                                     const nx_start_plan *plan);
bool nx_mgr_restart_policy_matches(const nx_unit *unit, int exit_code, int signal);
bool nx_mgr_restart_budget_take(const nx_unit *unit, unsigned *count,
                                uint64_t *window_start, uint64_t now);
typedef nx_error (*nx_mgr_kill_hook)(nx_proc *proc, int sig);

/* Test seam: production leaves this NULL. A non-NULL hook lets tests exercise
 * signal-delivery failure and verify that a later poll retries SIGKILL. */
void nx_mgr_set_kill_hook(nx_mgr_kill_hook hook);
nx_error nx_mgr_kill_process_group(nx_proc *proc);

void nx_mgr_exec_options(const nx_unit *unit, nx_proc_spawn_options *options);

typedef enum {
    NX_STOP_NO_PROCESS = 0,
    NX_STOP_EXITED,
    NX_STOP_STILL_ALIVE
} nx_stop_result;

nx_stop_result nx_mgr_stop_process(nx_proc *proc, bool *has_proc, uint64_t deadline,
                                   bool *timeout_hit);
unsigned nx_mgr_poll_instances(nx_manager *mgr);
nx_error nx_mgr_stop_instances(nx_manager *mgr);
nx_error nx_mgr_start_connection_packet(nx_manager *mgr, nx_activation_packet *packet);

#endif /* NEXORA_SERVICE_MANAGER_INTERNAL_H */
