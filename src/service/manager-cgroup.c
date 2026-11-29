#include "nexora/service/manager.h"

#include "process_internal.h"

void nx_manager_set_cgroup_root(nx_manager *mgr, const char *root)
{
    (void)mgr;
    nx_proc_set_cgroup_root(root);
}
