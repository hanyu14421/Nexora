#ifndef NEXORA_ENVIRONMENT_CGROUP_BASES_H
#define NEXORA_ENVIRONMENT_CGROUP_BASES_H

#include <stddef.h>

/* Maximum bytes per candidate cgroup path written by discovery. */
#define NX_CGROUP_BASE_STRIDE 300u

/* Fill out[] with unified-cgroup base paths derived from the same
 * authoritative self-cgroup + mountinfo discovery used by environment
 * reporting. root is the evidence-tree prefix ("/" for the live host).
 * Returns 0 when the process has no v2 self entry, when discovery input is
 * truncated, or when no candidate maps. Candidate ordering and mount-root
 * handling are therefore identical in both consumers. */
size_t nx_cgroup_discover_v2_bases(const char *root, char *out, size_t stride,
                                   size_t max);

#endif
