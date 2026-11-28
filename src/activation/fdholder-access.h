/* s6 access-rules subset for the fdholder: uid/gid key checks, allow/deny
 * files and the S6_FDHOLDER_* environment rights. */
#ifndef NEXORA_ACTIVATION_FDHOLDER_ACCESS_H
#define NEXORA_ACTIVATION_FDHOLDER_ACCESS_H

#include <stdbool.h>
#include <regex.h>
#include <sys/types.h>

typedef struct {
    bool allowed;
    bool permissive; /* no rules directory: local socket permissions only */
    bool can_list;
    bool can_getdump;
    bool can_setdump;
    bool has_rre;
    bool has_wre;
    regex_t rre;
    regex_t wre;
} nx_fdh_auth;

int nx_fdh_authorize(const char *rules, int client, nx_fdh_auth *auth);
/* Validate a CDB rules file before the daemon starts. Returns 0 when it has
 * the s6 CDB header and can be read, -1 otherwise. */
int nx_fdh_rules_check(const char *path);
void nx_fdh_authorize_free(nx_fdh_auth *auth);
bool nx_fdh_auth_store(const nx_fdh_auth *auth, const char *id);
bool nx_fdh_auth_retrieve(const nx_fdh_auth *auth, const char *id);

#endif
