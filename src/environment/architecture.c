#include "nexora/environment/architecture.h"

#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

const char *nx_architecture_name(nx_architecture arch)
{
    switch (arch) {
    case NX_ARCH_X86_64:
        return "x86_64";
    case NX_ARCH_I686:
        return "i686";
    case NX_ARCH_AARCH64:
        return "aarch64";
    case NX_ARCH_ARM:
        return "arm";
    case NX_ARCH_RISCV64:
        return "riscv64";
    case NX_ARCH_PPC64LE:
        return "ppc64le";
    case NX_ARCH_S390X:
        return "s390x";
    case NX_ARCH_LOONGARCH64:
        return "loongarch64";
    case NX_ARCH_UNKNOWN:
    default:
        return "unknown";
    }
}

nx_architecture nx_architecture_from_machine(const char *machine)
{
    if (machine == NULL) {
        return NX_ARCH_UNKNOWN;
    }
    if (strcmp(machine, "x86_64") == 0 || strcmp(machine, "amd64") == 0) {
        return NX_ARCH_X86_64;
    }
    if (strcmp(machine, "i386") == 0 || strcmp(machine, "i486") == 0 ||
        strcmp(machine, "i586") == 0 || strcmp(machine, "i686") == 0) {
        return NX_ARCH_I686;
    }
    if (strcmp(machine, "aarch64") == 0 || strcmp(machine, "arm64") == 0) {
        return NX_ARCH_AARCH64;
    }
    if (strncmp(machine, "armv", 4) == 0 || strcmp(machine, "arm") == 0) {
        return NX_ARCH_ARM;
    }
    if (strcmp(machine, "riscv64") == 0) {
        return NX_ARCH_RISCV64;
    }
    if (strcmp(machine, "ppc64le") == 0) {
        return NX_ARCH_PPC64LE;
    }
    if (strcmp(machine, "s390x") == 0) {
        return NX_ARCH_S390X;
    }
    if (strcmp(machine, "loongarch64") == 0) {
        return NX_ARCH_LOONGARCH64;
    }
    return NX_ARCH_UNKNOWN;
}

nx_error nx_architecture_detect(nx_arch_info *info)
{
    struct utsname uts;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(info, 0, sizeof(*info));
    nx_evidence_init(&info->evidence);
    info->bits = (unsigned)(sizeof(void *) * 8u);

    if (uname(&uts) != 0) {
        info->status = NX_STATUS_ERROR;
        (void)nx_evidence_add(&info->evidence, "uname", NX_STATUS_ERROR, NX_CONFIDENCE_NONE,
                              "uname failed");
        return NX_ERR_IO;
    }
    (void)snprintf(info->machine, sizeof(info->machine), "%s", uts.machine);
    info->arch = nx_architecture_from_machine(uts.machine);
    if (info->arch == NX_ARCH_UNKNOWN) {
        info->status = NX_STATUS_UNKNOWN;
        info->confidence = NX_CONFIDENCE_NONE;
        (void)nx_evidence_add(&info->evidence, "uname/machine", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "unrecognised machine=%s", uts.machine);
    } else {
        info->status = NX_STATUS_DETECTED;
        info->confidence = NX_CONFIDENCE_HIGH;
        (void)nx_evidence_add(&info->evidence, "uname/machine", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "machine=%s word_size=%u", uts.machine,
                              info->bits);
    }
    return NX_OK;
}
