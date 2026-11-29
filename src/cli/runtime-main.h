/* Shared runtime entry used by nx-runtime and nx-init. */
#ifndef NEXORA_CLI_RUNTIME_MAIN_H
#define NEXORA_CLI_RUNTIME_MAIN_H

#include <stdbool.h>

/* require_pid1: refuse to start unless the process is PID 1. nx-runtime keeps
 * its historical PID-1 auto-detection; nx-init sets this to true so an init
 * binary can never silently run as an ordinary daemon. */
int nx_runtime_main(int argc, char **argv, bool require_pid1);

#endif /* NEXORA_CLI_RUNTIME_MAIN_H */
