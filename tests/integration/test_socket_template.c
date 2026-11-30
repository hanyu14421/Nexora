#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/service/manager.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static const char *resolve_helper(char *buf, size_t cap)
{
    if (access(NX_TEMPLATE_HELPER, X_OK) == 0) {
        (void)snprintf(buf, cap, "%s", NX_TEMPLATE_HELPER);
    } else {
        (void)snprintf(buf, cap, "build/tests/nx_test_template_service");
    }
    return buf;
}

static int write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }
    (void)fprintf(f, "%s", text);
    (void)fclose(f);
    return 0;
}

int main(void)
{
    char root[] = "/tmp/nx-socktmpl-XXXXXX";
    char dir[300];
    char file[400];
    char text[1024];
    char name[128];
    char log_path[512];
    char helper[512];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_activation act;
    nx_unit_diag diag;
    nx_activation_request req;
    bool ready = false;
    int client;
    int status = 0;
    struct sockaddr_in addr;

    CHECK(mkdtemp(root) != NULL);
    (void)snprintf(dir, sizeof(dir), "%s/units", root);
    CHECK(mkdir(dir, 0700) == 0);
    (void)snprintf(file, sizeof(file), "%s/tmpl@.service", dir);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nExecStart=%s %%i\nTimeoutStartSec=2\nTimeoutStopSec=2\n",
                   resolve_helper(helper, sizeof(helper)));
    CHECK(write_file(file, text) == 0);
    (void)snprintf(file, sizeof(file), "%s/tmpl.socket", dir);
    (void)snprintf(text, sizeof(text),
                   "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nService=tmpl@\n"
                   "MaxConnections=2\nLogDirectory=%s/logs\n", root);
    CHECK(write_file(file, text) == 0);
    (void)snprintf(file, sizeof(file), "%s/logs", root);
    CHECK(mkdir(file, 0700) == 0);

    CHECK(nx_manager_load_dir(&mgr, dir, &diag) == NX_OK);
    nx_activation_init(&act);
    if (nx_activation_load_dir(&act, dir, &diag) != NX_OK) {
        (void)fprintf(stderr, "diag: %s\n", nx_unit_diag_message(&diag));
        return 1;
    }
    CHECK(nx_activation_prepare(&act) == NX_OK);

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)nx_activation_bound_port(&act, "tmpl"));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(addr.sin_port != 0);
    client = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(client >= 0);
    CHECK(connect(client, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    CHECK(nx_activation_wait(&act, 500, &req, &ready) == NX_OK);
    CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    CHECK(nx_manager_start_activation(&mgr, &req) == NX_OK);
    CHECK(nx_manager_instance_count(&mgr) == 1);
    CHECK(nx_manager_instance_name(&mgr, 0, name, sizeof(name)));
    CHECK(strncmp(name, "tmpl@", 5) == 0);
    CHECK(strchr(name, '%') == NULL);
    CHECK(strlen(name) > strlen(".service"));
    CHECK(strcmp(name + strlen(name) - strlen(".service"), ".service") == 0);
    CHECK(write(client, "hey", 3) == 3);
    {
        char buf[8];
        CHECK(read(client, buf, sizeof(buf)) == 3);
        CHECK(memcmp(buf, "hey", 3) == 0);
    }
    close(client);
    (void)snprintf(log_path, sizeof(log_path), "%s/logs/%s.log", root, name);
    CHECK(access(log_path, F_OK) == 0);
    CHECK(nx_manager_shutdown(&mgr) == NX_OK);
    nx_activation_close(&act);
    (void)status;
    (void)printf("socket template checks passed\n");
    return 0;
}
