#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

static void finalize_instance_close(nx_manager *mgr, nx_instance *inst)
{
    inst->active = false;
    nx_mgr_release_instance_leases(mgr, inst);
    nx_activation_packet_close(&inst->connection);
    nx_output_close(&inst->output);
    inst->has_proc = false;
    inst->group_kill_sent = false;
    inst->restart_pending = false;
    inst->output_closing = false;
    inst->output_deadline_ms = 0;
}

void nx_mgr_close_instance(nx_manager *mgr, nx_instance *inst)
{
    uint64_t now;

    inst->has_proc = false;
    inst->group_kill_sent = false;
    inst->restart_pending = false;
    if (inst->output.fd[0] >= 0 || inst->output.fd[1] >= 0) {
        now = nx_mgr_now_ms();
        if (!inst->output_closing) {
            inst->output_closing = true;
            inst->output_deadline_ms = now + 2000u;
        }
        (void)nx_output_drain(mgr, &inst->output, "instance", inst->name,
                              64u * 1024u);
        if (inst->output.fd[0] >= 0 || inst->output.fd[1] >= 0) {
            if (now < inst->output_deadline_ms) {
                return; /* Keep the slot and read ends across poll iterations. */
            }
            nx_output_abandon(mgr, &inst->output, "instance", inst->name,
                              "output abandoned after handler exit; writers still open");
        }
    }
    finalize_instance_close(mgr, inst);
}
