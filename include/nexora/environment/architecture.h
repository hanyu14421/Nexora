/* CPU architecture as reported by uname, normalised into Nexora terms. */
#ifndef NEXORA_ENVIRONMENT_ARCHITECTURE_H
#define NEXORA_ENVIRONMENT_ARCHITECTURE_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_ARCH_UNKNOWN = 0,
    NX_ARCH_X86_64,
    NX_ARCH_I686,
    NX_ARCH_AARCH64,
    NX_ARCH_ARM,
    NX_ARCH_RISCV64,
    NX_ARCH_PPC64LE,
    NX_ARCH_S390X,
    NX_ARCH_LOONGARCH64
} nx_architecture;

typedef struct {
    nx_architecture arch;
    char machine[65];
    unsigned bits;
    nx_status status;
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_arch_info;

const char *nx_architecture_name(nx_architecture arch);
nx_architecture nx_architecture_from_machine(const char *machine);
nx_error nx_architecture_detect(nx_arch_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_ARCHITECTURE_H */
