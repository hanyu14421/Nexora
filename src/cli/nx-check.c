#define _POSIX_C_SOURCE 200809L

#include "nexora/check/check.h"

int main(int argc, char **argv)
{
    /* nx-check is dinit-check's counterpart: the same verify front end as
     * `nx verify`, without requiring the unified entry point. */
    if (argc > 0) {
        argv[0] = (char *)"verify";
    }
    return nx_check_cli(argc, argv);
}
