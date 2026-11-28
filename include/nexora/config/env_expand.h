#ifndef NEXORA_CONFIG_ENV_EXPAND_H
#define NEXORA_CONFIG_ENV_EXPAND_H

#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Expand $NAME and ${NAME} in a configuration value.
 *
 * Resolution order is earlier entries of the same unit (already expanded),
 * then the process environment. PATH always resolves to NX_DEFAULT_PATH so
 * parsing does not depend on whether the caller's PATH includes sbin.
 *
 * Supported forms:
 *   $NAME              required, error if unset
 *   ${NAME}            required, error if unset
 *   ${NAME:-default}   literal default when unset or empty
 *   $$                 literal '$'
 *
 * Expansion is single-pass: a resolved value is inserted literally and is not
 * rescanned, so values cannot trigger recursive expansion or command
 * substitution. A '$' followed by something other than a name, '{' or '$'
 * is kept literally.
 */
nx_error nx_env_expand(const char *input, char *out, size_t cap, int line,
                       const char *const *entries, size_t entry_count, nx_unit_diag *diag);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CONFIG_ENV_EXPAND_H */
