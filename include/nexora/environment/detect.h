/* Aggregate environment snapshot.
 *
 * The Service Manager consumes this struct; it must decide capabilities per
 * feature from the individual probes instead of inferring them from the
 * execution environment alone. */
#ifndef NEXORA_ENVIRONMENT_DETECT_H
#define NEXORA_ENVIRONMENT_DETECT_H

#include <stdbool.h>

#include "nexora/common/error.h"
#include "nexora/environment/architecture.h"
#include "nexora/environment/capabilities.h"
#include "nexora/environment/cgroup.h"
#include "nexora/environment/container.h"
#include "nexora/environment/distro.h"
#include "nexora/environment/host-type.h"
#include "nexora/environment/init.h"
#include "nexora/environment/kernel.h"
#include "nexora/environment/libc.h"
#include "nexora/environment/namespace.h"
#include "nexora/environment/runtime.h"
#include "nexora/environment/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    nx_host_type_info host;
    nx_container_info container;
    nx_nesting_info nesting;
    nx_runtime_info runtime;
    nx_namespace_info namespaces;
    nx_cgroup_info cgroup;
    nx_distro_info distro;
    nx_arch_info architecture;
    nx_libc_info libc;
    nx_kernel_info kernel;
    nx_init_info init;
    nx_capability_info capabilities;
    /* Cross module summary: which probes worked and which did not. */
    nx_evidence_list summary;
    bool partial; /* at least one probe was inaccessible or failed */
} nx_environment;

/* root == NULL means the real filesystem. A fixture root can be supplied in
 * tests; all detection remains read-only either way. */
nx_error nx_environment_detect(nx_environment *environment, const char *root);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_DETECT_H */
