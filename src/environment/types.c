#include "nexora/environment/types.h"

#include <string.h>

const char *nx_execution_environment_name(nx_execution_environment environment)
{
    switch (environment) {
    case NX_EXECUTION_HOST:
        return "host/non-container";
    case NX_EXECUTION_CONTAINER:
        return "container";
    case NX_EXECUTION_UNKNOWN:
    default:
        return "unknown";
    }
}

const char *nx_container_type_name(nx_container_type type)
{
    switch (type) {
    case NX_CONTAINER_NONE:
        return "none";
    case NX_CONTAINER_UNKNOWN:
        return "unknown-container";
    case NX_CONTAINER_DOCKER:
        return "docker";
    case NX_CONTAINER_PODMAN:
        return "podman";
    case NX_CONTAINER_LXC:
        return "lxc";
    case NX_CONTAINER_LXD:
        return "lxd";
    case NX_CONTAINER_SYSTEMD_NSPAWN:
        return "systemd-nspawn";
    case NX_CONTAINER_OPENVZ:
        return "openvz";
    case NX_CONTAINER_OTHER:
        return "other";
    default:
        return "invalid";
    }
}

const char *nx_container_runtime_name(nx_container_runtime runtime)
{
    switch (runtime) {
    case NX_RUNTIME_NONE:
        return "none";
    case NX_RUNTIME_UNKNOWN:
        return "unknown-runtime";
    case NX_RUNTIME_DOCKER:
        return "docker";
    case NX_RUNTIME_PODMAN:
        return "podman";
    case NX_RUNTIME_CONTAINERD:
        return "containerd";
    case NX_RUNTIME_CRIO:
        return "cri-o";
    case NX_RUNTIME_LXC:
        return "lxc";
    case NX_RUNTIME_LXD:
        return "lxd";
    case NX_RUNTIME_SYSTEMD_NSPAWN:
        return "systemd-nspawn";
    case NX_RUNTIME_OTHER:
        return "other";
    default:
        return "invalid";
    }
}

const char *nx_orchestration_name(nx_orchestration orchestration)
{
    switch (orchestration) {
    case NX_ORCHESTRATION_NONE:
        return "none";
    case NX_ORCHESTRATION_KUBERNETES:
        return "kubernetes";
    case NX_ORCHESTRATION_UNKNOWN:
    default:
        return "unknown";
    }
}

nx_container_type nx_container_type_from_token(const char *token)
{
    if (token == NULL || token[0] == '\0') {
        return NX_CONTAINER_NONE;
    }
    if (strcmp(token, "docker") == 0) {
        return NX_CONTAINER_DOCKER;
    }
    if (strcmp(token, "podman") == 0) {
        return NX_CONTAINER_PODMAN;
    }
    if (strcmp(token, "lxc") == 0) {
        return NX_CONTAINER_LXC;
    }
    if (strcmp(token, "lxd") == 0) {
        return NX_CONTAINER_LXD;
    }
    if (strcmp(token, "systemd-nspawn") == 0 || strcmp(token, "nspawn") == 0) {
        return NX_CONTAINER_SYSTEMD_NSPAWN;
    }
    if (strcmp(token, "openvz") == 0) {
        return NX_CONTAINER_OPENVZ;
    }
    if (strcmp(token, "none") == 0) {
        return NX_CONTAINER_NONE;
    }
    return NX_CONTAINER_UNKNOWN;
}

nx_container_runtime nx_container_runtime_from_token(const char *token)
{
    if (token == NULL || token[0] == '\0') {
        return NX_RUNTIME_NONE;
    }
    if (strcmp(token, "docker") == 0) {
        return NX_RUNTIME_DOCKER;
    }
    if (strcmp(token, "podman") == 0 || strcmp(token, "libpod") == 0) {
        return NX_RUNTIME_PODMAN;
    }
    if (strcmp(token, "containerd") == 0 || strcmp(token, "cri-containerd") == 0) {
        return NX_RUNTIME_CONTAINERD;
    }
    if (strcmp(token, "crio") == 0 || strcmp(token, "cri-o") == 0) {
        return NX_RUNTIME_CRIO;
    }
    if (strcmp(token, "lxc") == 0) {
        return NX_RUNTIME_LXC;
    }
    if (strcmp(token, "lxd") == 0) {
        return NX_RUNTIME_LXD;
    }
    if (strcmp(token, "systemd-nspawn") == 0 || strcmp(token, "nspawn") == 0) {
        return NX_RUNTIME_SYSTEMD_NSPAWN;
    }
    return NX_RUNTIME_UNKNOWN;
}
