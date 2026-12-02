#ifndef NEXORA_FUZZ_SYSTEM_NAMESPACE_H
#define NEXORA_FUZZ_SYSTEM_NAMESPACE_H

#include "nexora/service/manager.h"

#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static bool system_namespace_available(void)
{
    pid_t child = fork();
    int status = 0;

    if (child == 0) {
        (void)execl("/usr/bin/unshare", "unshare", "--user", "--map-root-user",
                    "--mount", "--net", "--pid", "--fork", "/bin/true", (char *)NULL);
        _exit(127);
    }
    if (child < 0) {
        return false;
    }
    if (waitpid(child, &status, 0) != child) {
        return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool system_namespace_command(char *out, size_t size, const char *root)
{
    return snprintf(out, size,
                    "/usr/bin/unshare --user --map-root-user --mount --net --pid "
                    "--fork --kill-child=SIGKILL /bin/sh -c 'readlink /proc/self/ns/pid > %s/ns.pid; "
                    "readlink /proc/self/ns/net > %s/ns.net; "
                    "readlink /proc/self/ns/mnt > %s/ns.mnt; exit 0'",
                    root, root, root) < (int)size;
}

static bool system_write_namespace_unit(const char *root)
{
    char path[512];
    char command[1024];
    FILE *file;

    if (access("/usr/bin/unshare", X_OK) != 0 ||
        !system_namespace_command(command, sizeof(command), root)) {
        return false;
    }
    (void)snprintf(path, sizeof(path), "%s/fuzz-ns.service", root);
    file = fopen(path, "w");
    if (file == NULL) {
        return false;
    }
    (void)fprintf(file,
                  "[Unit]\nDescription=namespace probe\n\n"
                  "[Service]\nType=simple\nExecStart=%s\n"
                  "TimeoutStopSec=1\nRestart=no\n",
                  command);
    return fclose(file) == 0;
}

static bool system_read_ns(const char *path, char *out, size_t size)
{
    FILE *file = fopen(path, "r");
    size_t used;

    if (file == NULL) {
        return false;
    }
    used = fread(out, 1, size - 1, file);
    (void)fclose(file);
    if (used == 0) {
        return false;
    }
    out[used] = '\0';
    while (used > 0 && (out[used - 1] == '\n' || out[used - 1] == '\r')) {
        out[--used] = '\0';
    }
    return used > 0;
}

static bool system_namespace_differs(const char *kind, const char *root)
{
    char self_path[64];
    char child_path[512];
    char self_ns[128];
    char child_ns[128];

    (void)snprintf(self_path, sizeof(self_path), "/proc/self/ns/%s", kind);
    (void)snprintf(child_path, sizeof(child_path), "%s/ns.%s", root, kind);
    { ssize_t n = readlink(self_path, self_ns, sizeof(self_ns) - 1);
      if (n <= 0) { return false; }
      self_ns[n] = '\0'; }
    return system_read_ns(child_path, child_ns, sizeof(child_ns)) &&
           strcmp(self_ns, child_ns) != 0;
}

static void system_cleanup_namespace_unit(const char *root)
{
    char path[320];

    (void)snprintf(path, sizeof(path), "%s/fuzz-ns.service", root);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/ns.pid", root);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/ns.net", root);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/ns.mnt", root);
    (void)unlink(path);
}

static bool system_namespace_probe(nx_manager *mgr, const char *root)
{
    char path[512];
    unsigned i;

    if (!system_namespace_available()) {
        return true;
    }

    (void)snprintf(path, sizeof(path), "%s/ns.pid", root);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/ns.net", root);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/ns.mnt", root);
    (void)unlink(path);
    if (nx_manager_start(mgr, "fuzz-ns") != NX_OK) {
        return false;
    }
    for (i = 0; i < 400u; i++) {
        char pid[64];
        char net[64];
        char mnt[64];

        (void)snprintf(path, sizeof(path), "%s/ns.pid", root);
        if (system_read_ns(path, pid, sizeof(pid))) {
            (void)snprintf(path, sizeof(path), "%s/ns.net", root);
            if (system_read_ns(path, net, sizeof(net))) {
                (void)snprintf(path, sizeof(path), "%s/ns.mnt", root);
                if (system_read_ns(path, mnt, sizeof(mnt))) {
                    break;
                }
            }
        }
        (void)usleep(5000);
    }
    { bool p = system_namespace_differs("pid", root);
      bool n = system_namespace_differs("net", root);
      bool m = system_namespace_differs("mnt", root);
      if (!p || !n || !m) { return false; } }
    for (i = 0; i < 400u; i++) {
        nx_service *svc;

        (void)nx_manager_poll(mgr, 0);
        svc = nx_manager_find(mgr, "fuzz-ns");
        if (svc != NULL && !svc->has_proc &&
            nx_manager_state(mgr, "fuzz-ns") == NX_SERVICE_STOPPED) {
            return true;
        }
        (void)usleep(1000);
    }
    return false;
}

#endif /* NEXORA_FUZZ_SYSTEM_NAMESPACE_H */
