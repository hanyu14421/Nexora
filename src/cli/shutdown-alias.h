#ifndef NEXORA_CLI_SHUTDOWN_ALIAS_H
#define NEXORA_CLI_SHUTDOWN_ALIAS_H

/* Returns 0 when argv0 is not one of the shutdown aliases, otherwise
 * NX_SHUTDOWN_ALIAS_POWEROFF/REBOOT/HALT/SHUTDOWN. */
#define NX_SHUTDOWN_ALIAS_NONE 0
#define NX_SHUTDOWN_ALIAS_POWEROFF 1
#define NX_SHUTDOWN_ALIAS_REBOOT 2
#define NX_SHUTDOWN_ALIAS_HALT 3
#define NX_SHUTDOWN_ALIAS_SHUTDOWN 4

int nx_shutdown_alias_kind(const char *argv0);
int nx_shutdown_alias_cli(int kind, int argc, char **argv);

#endif /* NEXORA_CLI_SHUTDOWN_ALIAS_H */
