#define _POSIX_C_SOURCE 200809L

#include "log-cli.h"

int main(int argc, char **argv)
{
    return nx_log_cli(argc, argv);
}
