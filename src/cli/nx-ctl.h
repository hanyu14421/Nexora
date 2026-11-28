#ifndef NEXORA_CLI_NX_CTL_H
#define NEXORA_CLI_NX_CTL_H

/* Built-in `nx ctl`: a NXIPC/1 client for the unified runtime control
 * socket. It is intentionally not a lifecycle owner; every command is sent
 * to nx-runtime, which remains the only writer of service state. */
int nx_ctl_cli(int argc, char **argv);

#endif /* NEXORA_CLI_NX_CTL_H */
