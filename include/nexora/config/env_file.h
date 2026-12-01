/* Internal loader for Service EnvironmentFile= paths. */
#ifndef NEXORA_CONFIG_ENV_FILE_H
#define NEXORA_CONFIG_ENV_FILE_H

#include "nexora/config/unit.h"

nx_error nx_unit_load_environment_files(nx_unit *unit, nx_unit_diag *diag);

#endif
