/* Dedicated PID 1 entry point.
 *
 * nx-runtime keeps auto-detection for compatibility, but an init binary must
 * fail closed when it was not started as PID 1 instead of becoming a normal
 * daemon under a supervisor. */
#include "runtime-main.h"

int main(int argc, char **argv)
{
    return nx_runtime_main(argc, argv, true);
}
