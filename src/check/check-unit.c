/* Per-unit semantic checks. Syntax structure is already enforced by the shared
 * parser; this layer only judges meaning: required directives, values that
 * contradict each other and environment facts the checker cannot decide. */
#define _POSIX_C_SOURCE 200809L

#include "nexora/check/check.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "nexora/common/io.h"
#include "nexora/config/unit.h"
#include "nexora/service/target.h"
#include "nexora/timer/timer.h"

enum { NX_UNIT_KIND_NONE = 0, NX_UNIT_KIND_SERVICE, NX_UNIT_KIND_SOCKET,
       NX_UNIT_KIND_TIMER, NX_UNIT_KIND_TARGET };

static int unit_kind(const char *path)
{
    size_t n;

    if (path == NULL) {
        return NX_UNIT_KIND_NONE;
    }
    n = strlen(path);
    if (n > 8 && strcmp(path + n - 8, ".service") == 0) {
        return NX_UNIT_KIND_SERVICE;
    }
    if (n > 7 && strcmp(path + n - 7, ".socket") == 0) {
        return NX_UNIT_KIND_SOCKET;
    }
    if (n > 6 && strcmp(path + n - 6, ".timer") == 0) {
        return NX_UNIT_KIND_TIMER;
    }
    if (n > 7 && strcmp(path + n - 7, ".target") == 0) {
        return NX_UNIT_KIND_TARGET;
    }
    return NX_UNIT_KIND_NONE;
}

/* First shell token of ExecStart, copied without expansion. Returns false
 * when the command does not start with an absolute path (a relative command
 * is resolved by the shell at runtime, so it cannot be checked statically). */
static bool exec_program(const char *command, char *out, size_t cap)
{
    size_t i = 0;
    size_t n = 0;

    if (command == NULL || cap == 0) {
        return false;
    }
    while (command[i] == ' ' || command[i] == '\t') {
        i++;
    }
    if (command[i] != '/') {
        return false;
    }
    while (command[i] != '\0' && command[i] != ' ' && command[i] != '\t' && n + 1u < cap) {
        out[n++] = command[i++];
    }
    out[n] = '\0';
    return n > 0;
}

static void check_exec_program(nx_check_report *report, const char *file, const char *unit,
                               const char *key, const char *command)
{
    char program[NX_PATH_MAX];
    struct stat st;

    if (command == NULL || command[0] == '\0') {
        return;
    }
    if (!exec_program(command, program, sizeof(program))) {
        /* A shell pipeline or relative command is legal; syntax only. */
        return;
    }
    if (stat(program, &st) != 0) {
        (void)nx_check_add(report, NX_CHECK_UNVERIFIED, file, 0, unit, "Service", key,
                           "program not present in this environment; cannot verify",
                           "确认目标主机上存在该路径；本检查不启动任何进程");
        return;
    }
    if (access(program, X_OK) != 0) {
        (void)nx_check_add(report, NX_CHECK_WARNING, file, 0, unit, "Service", key,
                           "program exists but is not executable by this user",
                           "运行身份与文件权限需一致，否则启动会失败");
    }
}

/* Dependency identities keep their type suffix. A bare name means a service;
 * stripping every suffix would make `foo` depending on `foo.socket` look like
 * a self-reference even though they are different units. */
static void dep_identity(const char *in, char *out, size_t cap)
{
    size_t n = strlen(in);
    size_t cut = 0;

    if (n > 8 && strcmp(in + n - 8, ".service") == 0) {
        cut = 8;
    }
    n -= cut;
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

static void unit_identity(int kind, const char *name, char *out, size_t cap)
{
    const char *suffix = "";
    size_t used;

    if (kind == NX_UNIT_KIND_SOCKET) {
        suffix = ".socket";
    } else if (kind == NX_UNIT_KIND_TIMER) {
        suffix = ".timer";
    }
    if (cap == 0) {
        return;
    }
    used = strlen(name);
    if (used > cap - 1u) {
        used = cap - 1u;
    }
    memcpy(out, name, used);
    out[used] = '\0';
    if (kind != NX_UNIT_KIND_TARGET) {
        size_t n = strlen(suffix);

        if (n > cap - 1u - used) {
            n = cap - 1u - used;
        }
        memcpy(out + used, suffix, n);
        out[used + n] = '\0';
    }
}

static void check_dep_list(nx_check_report *report, const char *file, int kind,
                           const char *unit, const char *key, const char *flat,
                           size_t count)
{
    char self[NX_CHECK_NAME_MAX];
    size_t i;

    unit_identity(kind, unit, self, sizeof(self));
    for (i = 0; i < count; i++) {
        char dep[NX_CHECK_NAME_MAX];
        const char *name = flat + i * (size_t)NX_UNIT_NAME_MAX;

        dep_identity(name, dep, sizeof(dep));
        if (strcmp(dep, self) == 0) {
            (void)nx_check_add(report, NX_CHECK_ERROR, file, 0, unit, "Unit", key,
                               "unit references itself in a dependency list",
                               "删除该条目；自依赖无意义且会干扰调度");
        }
    }
}

static void check_unit_dependencies(nx_check_report *report, const char *file, int kind,
                                    const char *unit, const char (*requires)[NX_UNIT_NAME_MAX],
                                    size_t requires_count,
                                    const char (*wants)[NX_UNIT_NAME_MAX], size_t wants_count,
                                    const char (*after)[NX_UNIT_NAME_MAX], size_t after_count,
                                    const char (*before)[NX_UNIT_NAME_MAX], size_t before_count,
                                    const char (*conflicts)[NX_UNIT_NAME_MAX],
                                    size_t conflicts_count)
{
    check_dep_list(report, file, kind, unit, "Requires", &requires[0][0], requires_count);
    check_dep_list(report, file, kind, unit, "Wants", &wants[0][0], wants_count);
    check_dep_list(report, file, kind, unit, "After", &after[0][0], after_count);
    check_dep_list(report, file, kind, unit, "Before", &before[0][0], before_count);
    check_dep_list(report, file, kind, unit, "Conflicts", &conflicts[0][0], conflicts_count);
}

static void check_service(nx_check_report *report, const char *file, const nx_unit *unit)
{
    check_unit_dependencies(report, file, NX_UNIT_KIND_SERVICE, unit->name,
                            unit->requires, unit->requires_count,
                            unit->wants, unit->wants_count,
                            unit->after, unit->after_count,
                            unit->before, unit->before_count,
                            unit->conflicts, unit->conflicts_count);
    if (unit->kind == NX_UNIT_KIND_PROCESS || unit->kind == NX_UNIT_KIND_SCRIPTED) {
        check_exec_program(report, file, unit->name, "ExecStart", unit->exec_start);
    }
    if (unit->has_exec_stop) {
        check_exec_program(report, file, unit->name, "ExecStop", unit->exec_stop);
    }
    if (unit->has_exec_reload) {
        check_exec_program(report, file, unit->name, "ExecReload", unit->exec_reload);
    }
    /* Only an explicitly written RestartSec is worth a warning: the parser
     * default cannot be told apart from `RestartSec=` otherwise, and warning
     * about a value the file never contained would be noise. */
    if (unit->has_restart_sec && unit->restart == NX_RESTART_NO) {
        (void)nx_check_add(report, NX_CHECK_WARNING, file, 0, unit->name, "Service",
                           "RestartSec",
                           "RestartSec is set while Restart=no makes it inactive",
                           "要么设置 Restart=on-failure|always，要么删除 RestartSec");
    }
    if (unit->run_in_cgroup[0] == '/' && access(unit->run_in_cgroup, F_OK) != 0) {
        (void)nx_check_add(report, NX_CHECK_UNVERIFIED, file, 0, unit->name, "Service",
                           "RunInCgroup",
                           "absolute cgroup path is not present in this environment",
                           "运行时会重新探测；本检查不会创建 cgroup");
    }
    if (unit->has_working_directory && unit->working_directory[0] == '/') {
        struct stat st;
        if (stat(unit->working_directory, &st) == 0 && !S_ISDIR(st.st_mode)) {
            (void)nx_check_add(report, NX_CHECK_ERROR, file, 0, unit->name, "Service",
                               "WorkingDirectory", "WorkingDirectory exists but is not a directory",
                               "改为目录路径，或由部署阶段创建该目录");
        }
    }
}

static void check_socket(nx_check_report *report, const char *file, const nx_socket_unit *unit)
{
    size_t i;
    size_t j;

    check_unit_dependencies(report, file, NX_UNIT_KIND_SOCKET, unit->name,
                            unit->requires, unit->requires_count,
                            unit->wants, unit->wants_count,
                            unit->after, unit->after_count,
                            unit->before, unit->before_count,
                            unit->conflicts, unit->conflicts_count);
    if (unit->endpoint_count == 0) {
        (void)nx_check_add(report, NX_CHECK_ERROR, file, 0, unit->name, "Socket", "",
                           "socket unit has no Listen directive",
                           "至少需要一个 ListenStream/ListenDatagram/ListenSequentialPacket");
    }
    if (unit->service[0] == '\0') {
        (void)nx_check_add(report, NX_CHECK_ERROR, file, 0, unit->name, "Socket", "Service",
                           "socket unit has no target service",
                           "设置 Service=<name>，激活时由统一生命周期引擎启动该服务");
    }
    for (i = 0; i < unit->endpoint_count; i++) {
        for (j = i + 1u; j < unit->endpoint_count; j++) {
            if (unit->endpoints[i].kind == unit->endpoints[j].kind &&
                strcmp(unit->endpoints[i].address, unit->endpoints[j].address) == 0) {
                (void)nx_check_add(report, NX_CHECK_WARNING, file, 0, unit->name, "Socket",
                                   "Listen", "duplicate listen address in one socket unit",
                                   "合并重复的 Listen 行，避免同一端点被绑定两次");
                break;
            }
        }
    }
}

static void check_timer(nx_check_report *report, const char *file, const nx_timer_unit *unit)
{
    bool has_trigger = unit->calendar_count > 0 || unit->calendar_set || unit->has_boot ||
                       unit->has_startup || unit->has_active || unit->has_unit_active ||
                       unit->has_unit_inactive || unit->trigger_count > 0;

    check_unit_dependencies(report, file, NX_UNIT_KIND_TIMER, unit->name,
                            unit->requires, unit->requires_count,
                            unit->wants, unit->wants_count,
                            unit->after, unit->after_count,
                            unit->before, unit->before_count,
                            unit->conflicts, unit->conflicts_count);
    if (!has_trigger) {
        (void)nx_check_add(report, NX_CHECK_ERROR, file, 0, unit->name, "Timer", "",
                           "timer unit has no trigger",
                           "至少需要 OnCalendar 或 OnBootSec/OnStartupSec/OnActiveSec 等之一");
    }
    if (unit->service[0] == '\0') {
        (void)nx_check_add(report, NX_CHECK_ERROR, file, 0, unit->name, "Timer", "Unit",
                           "timer unit has no target service",
                           "设置 Unit=<name>.service，触发时由统一生命周期引擎启动");
    }
    if (unit->persistent && unit->calendar_count == 0 && !unit->calendar_set) {
        (void)nx_check_add(report, NX_CHECK_WARNING, file, 0, unit->name, "Timer",
                           "Persistent",
                           "Persistent=yes has no effect without an OnCalendar trigger",
                           "删除 Persistent，或补充 OnCalendar");
    }
}

static void check_target(nx_check_report *report, const char *file, const nx_unit *unit)
{
    check_unit_dependencies(report, file, NX_UNIT_KIND_TARGET, unit->name,
                            unit->requires, unit->requires_count,
                            unit->wants, unit->wants_count,
                            unit->after, unit->after_count,
                            unit->before, unit->before_count,
                            unit->conflicts, unit->conflicts_count);
}

void nx_check_service_unit(const nx_unit *unit, const char *file, nx_check_report *report)
{
    if (unit != NULL) {
        check_service(report, file, unit);
    }
}

void nx_check_socket_unit(const nx_socket_unit *unit, const char *file, nx_check_report *report)
{
    if (unit != NULL) {
        check_socket(report, file, unit);
    }
}

void nx_check_timer_unit(const nx_timer_unit *unit, const char *file, nx_check_report *report)
{
    if (unit != NULL) {
        check_timer(report, file, unit);
    }
}

void nx_check_target_unit(const nx_unit *unit, const char *file, nx_check_report *report)
{
    if (unit != NULL) {
        check_target(report, file, unit);
    }
}

/* Parse one file and run the kind specific layer. Cross-unit relations are
 * handled by nx_check_dir(). */
void nx_check_file(nx_check_report *report, const char *path)
{
    nx_unit_diag diag;

    if (report == NULL || path == NULL) {
        return;
    }
    report->files++;
    switch (unit_kind(path)) {
    case NX_UNIT_KIND_SERVICE: {
        nx_unit unit;
        nx_unit_init(&unit);
        if (nx_unit_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit.name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        check_service(report, path, &unit);
        break;
    }
    case NX_UNIT_KIND_SOCKET: {
        nx_socket_unit unit;
        memset(&unit, 0, sizeof(unit));
        if (nx_socket_unit_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit.name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        check_socket(report, path, &unit);
        break;
    }
    case NX_UNIT_KIND_TIMER: {
        nx_timer_unit unit;
        memset(&unit, 0, sizeof(unit));
        if (nx_timer_unit_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit.name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        check_timer(report, path, &unit);
        break;
    }
    case NX_UNIT_KIND_TARGET: {
        nx_unit unit;
        nx_unit_init(&unit);
        if (nx_target_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit.name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        check_target(report, path, &unit);
        break;
    }
    default:
        (void)nx_check_add(report, NX_CHECK_ERROR, path, 0, "", "", "",
                           "unsupported unit type (expected .service, .socket, .timer or .target)",
                           "nx verify 只接受上述四种 Unit 文件");
        break;
    }
}
