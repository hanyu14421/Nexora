#ifndef NEXORA_CLI_RECOVERY_PROMPT_H
#define NEXORA_CLI_RECOVERY_PROMPT_H

#include "nexora/pid1/console.h"

/* Dinit-style recovery menu on the PID 1 boot console. Falls back to
 * automatic recovery when no readable console is available. */
int nx_recovery_prompt_console(void *ctx, const char *reason, bool recovery_available);

#endif /* NEXORA_CLI_RECOVERY_PROMPT_H */
