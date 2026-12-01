#define _POSIX_C_SOURCE 200809L

#include "runtime-internal.h"
#include "nexora/service/target.h"

#include <stdio.h>
#include <string.h>

static void set_error(nx_runtime *runtime, const char *message)
{
    if (runtime == NULL) {
        return;
    }
    (void)snprintf(runtime->last_error, sizeof(runtime->last_error), "%s", message);
}

static void add_suffix(char *dst, size_t cap, const char *stem, const char *suffix)
{
    size_t stem_len = strlen(stem);
    size_t suffix_len = strlen(suffix);

    if (stem_len + suffix_len >= cap) {
        stem_len = cap - 1u - suffix_len;
    }
    memcpy(dst, stem, stem_len);
    memcpy(dst + stem_len, suffix, suffix_len + 1u);
}

static void copy_socket_template(nx_unit *u, const nx_socket_unit *su)
{
    nx_unit_init(u);
    add_suffix(u->name, sizeof(u->name), su->name, ".socket");
    (void)snprintf(u->description, sizeof(u->description), "%s",
                   su->description[0] != '\0' ? su->description : "socket unit");
    u->kind = NX_UNIT_KIND_INTERNAL;
    u->ready = NX_UNIT_READY_IMMEDIATE;
    u->requires_count = su->requires_count;
    u->wants_count = su->wants_count;
    u->after_count = su->after_count;
    u->before_count = su->before_count;
    u->conflicts_count = su->conflicts_count;
    for (size_t j = 0; j < su->requires_count && j < NX_UNIT_DEPS_MAX; j++) {
        (void)snprintf(u->requires[j], NX_UNIT_NAME_MAX, "%s", su->requires[j]);
    }
    for (size_t j = 0; j < su->wants_count && j < NX_UNIT_DEPS_MAX; j++) {
        (void)snprintf(u->wants[j], NX_UNIT_NAME_MAX, "%s", su->wants[j]);
    }
    for (size_t j = 0; j < su->after_count && j < NX_UNIT_DEPS_MAX; j++) {
        (void)snprintf(u->after[j], NX_UNIT_NAME_MAX, "%s", su->after[j]);
    }
    for (size_t j = 0; j < su->before_count && j < NX_UNIT_DEPS_MAX; j++) {
        (void)snprintf(u->before[j], NX_UNIT_NAME_MAX, "%s", su->before[j]);
    }
    for (size_t j = 0; j < su->conflicts_count && j < NX_UNIT_DEPS_MAX; j++) {
        (void)snprintf(u->conflicts[j], NX_UNIT_NAME_MAX, "%s", su->conflicts[j]);
    }
}

nx_error nx_runtime_register_prepared(nx_runtime *runtime)
{
    nx_unit targets[NX_TARGET_MAX];
    size_t target_count = 0;
    nx_unit templates[NX_UNIT_MAX];
    size_t prepared_count = 0;
    size_t i;
    nx_error err;

    err = nx_target_load_dir(runtime->unit_dir, targets, NX_TARGET_MAX, &target_count,
                             &runtime->last_diag);
    if (err != NX_OK) {
        set_error(runtime, nx_unit_diag_message(&runtime->last_diag));
        return err;
    }
    for (i = 0; i < runtime->activation.unit_count && prepared_count < NX_UNIT_MAX; i++) {
        const nx_socket_unit *su = &runtime->activation.units[i];

        if (strlen(su->name) + 8 >= sizeof(templates[0].name)) {
            set_error(runtime, "socket unit name too long for the dependency graph");
            return NX_ERR_PARSE;
        }
        copy_socket_template(&templates[prepared_count], su);
        prepared_count++;
    }
    for (i = 0; i < runtime->timers.unit_count && prepared_count < NX_UNIT_MAX; i++) {
        nx_unit *u = &templates[prepared_count];
        const char *name = runtime->timers.units[i].name;

        if (strlen(name) + 7 >= sizeof(u->name)) {
            set_error(runtime, "timer unit name too long for the dependency graph");
            return NX_ERR_PARSE;
        }
        nx_unit_init(u);
        add_suffix(u->name, sizeof(u->name), name, ".timer");
        (void)snprintf(u->description, sizeof(u->description), "timer unit");
        u->kind = NX_UNIT_KIND_INTERNAL;
        u->ready = NX_UNIT_READY_IMMEDIATE;
        u->requires_count = runtime->timers.units[i].requires_count;
        u->wants_count = runtime->timers.units[i].wants_count;
        u->after_count = runtime->timers.units[i].after_count;
        u->before_count = runtime->timers.units[i].before_count;
        u->conflicts_count = runtime->timers.units[i].conflicts_count;
        for (size_t j = 0; j < u->requires_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(u->requires[j], NX_UNIT_NAME_MAX, "%s",
                           runtime->timers.units[i].requires[j]);
        }
        for (size_t j = 0; j < u->wants_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(u->wants[j], NX_UNIT_NAME_MAX, "%s",
                           runtime->timers.units[i].wants[j]);
        }
        for (size_t j = 0; j < u->after_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(u->after[j], NX_UNIT_NAME_MAX, "%s",
                           runtime->timers.units[i].after[j]);
        }
        for (size_t j = 0; j < u->before_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(u->before[j], NX_UNIT_NAME_MAX, "%s",
                           runtime->timers.units[i].before[j]);
        }
        for (size_t j = 0; j < u->conflicts_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(u->conflicts[j], NX_UNIT_NAME_MAX, "%s",
                           runtime->timers.units[i].conflicts[j]);
        }
        prepared_count++;
    }
    for (i = 0; i < target_count && prepared_count < NX_UNIT_MAX; i++) {
        templates[prepared_count++] = targets[i];
    }
    /* Sockets are bound and timers armed before any service starts. Prepared
     * internal nodes give a service Require=/After= over activation units and
     * .target files correct ordering and release semantics without spawning. */
    err = nx_manager_register_prepared_templates(&runtime->manager, templates,
                                                 prepared_count, &runtime->last_diag);
    if (err != NX_OK) {
        set_error(runtime, nx_unit_diag_message(&runtime->last_diag));
        return err;
    }
    return NX_OK;
}
