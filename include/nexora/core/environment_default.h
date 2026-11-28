/* Default environment provider, backed by the detection module.
 *
 * This is the only place where the Service Manager core meets the concrete
 * detection implementation. The adapter layer is deliberately separate from
 * `nexora_smcore`, which links only the common layer, so the core can be built
 * and tested without any detection code present.
 *
 * Initialisation order:
 *   1. nx_core_env_init(&env);
 *   2. const provider = nx_core_env_provider_default();
 *   3. nx_core_env_build(&env, provider);   // first snapshot
 *   4. nx_core_env_refresh(&env, provider); // periodic / on demand re-sample
 *
 * The provider is stateless and re-runs detection on every sample; callers
 * that need a cheap steady-state read should cache the view. */
#ifndef NEXORA_CORE_ENVIRONMENT_DEFAULT_H
#define NEXORA_CORE_ENVIRONMENT_DEFAULT_H

#include "nexora/core/environment.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Static provider instance; do not free it. */
const nx_core_env_provider *nx_core_env_provider_default(void);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CORE_ENVIRONMENT_DEFAULT_H */
