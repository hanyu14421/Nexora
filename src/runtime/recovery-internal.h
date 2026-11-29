#ifndef NEXORA_RUNTIME_RECOVERY_INTERNAL_H
#define NEXORA_RUNTIME_RECOVERY_INTERNAL_H

#include "nexora/runtime/runtime.h"

/* Advance the boot transaction and recovery state machine. Called once per
 * nx_runtime_poll(), after the manager has advanced its jobs. */
void nx_runtime_recovery_step(nx_runtime *runtime);

#endif /* NEXORA_RUNTIME_RECOVERY_INTERNAL_H */
