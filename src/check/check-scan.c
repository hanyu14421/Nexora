/* Directory scan plus cross-unit relations: dependency targets, ordering
 * cycles, Requires/Conflicts contradictions and Socket/Timer Service= targets.
 *
 * Every file is analysed independently, so one broken unit never hides the
 * rest: only that file's remaining checks are skipped. Cross-unit checks need
 * a complete catalog, so they use the units that parsed successfully. */
#define _POSIX_C_SOURCE 200809L

#include "nexora/check/check.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#include "nexora/activation/socket.h"
#include "nexora/common/io.h"
#include "nexora/config/unit.h"
#include "nexora/service/target.h"
#include "nexora/timer/timer.h"

enum { NX_ENTRY_NONE = 0, NX_ENTRY_SERVICE, NX_ENTRY_SOCKET, NX_ENTRY_TIMER,
       NX_ENTRY_TARGET };

typedef struct {
    char name[NX_CHECK_NAME_MAX];
    char file[NX_CHECK_FILE_MAX];
    int kind;
} nx_check_entry;

typedef struct {
    nx_check_entry entries[NX_CHECK_UNIT_MAX];
    size_t count;
    bool edges[NX_CHECK_UNIT_MAX][NX_CHECK_UNIT_MAX]; /* row starts before column */
    unsigned color[NX_CHECK_UNIT_MAX];                /* 0 white, 1 gray, 2 black */
    int path[NX_CHECK_UNIT_MAX];
    bool cycle_reported;
    bool settled[NX_CHECK_UNIT_MAX]; /* nodes of an already reported cycle */
    nx_check_report *report;
} nx_check_catalog;

static int kind_of(const char *name)
{
    size_t n = strlen(name);

    if (n > 8 && strcmp(name + n - 8, ".service") == 0) {
        return NX_ENTRY_SERVICE;
    }
    if (n > 7 && strcmp(name + n - 7, ".socket") == 0) {
        return NX_ENTRY_SOCKET;
    }
    if (n > 6 && strcmp(name + n - 6, ".timer") == 0) {
        return NX_ENTRY_TIMER;
    }
    if (n > 7 && strcmp(name + n - 7, ".target") == 0) {
        return NX_ENTRY_TARGET;
    }
    return NX_ENTRY_NONE;
}

/* Names in dependencies and Service= may carry the unit type suffix while the
 * catalog stores the stem only; normalise before lookup. */
static void normalize_name(const char *in, char *out, size_t cap)
{
    size_t n;
    size_t cut = 0;

    if (in == NULL || out == NULL || cap == 0) {
        return;
    }
    n = strlen(in);
    if (n > 8 && strcmp(in + n - 8, ".service") == 0) {
        cut = 8;
    } else if (n > 7 && strcmp(in + n - 7, ".socket") == 0) {
        cut = 7;
    } else if (n > 6 && strcmp(in + n - 6, ".timer") == 0) {
        cut = 6;
    } else if (n > 7 && strcmp(in + n - 7, ".target") == 0) {
        cut = 7;
    }
    n -= cut;
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

static const char *kind_suffix(int kind)
{
    switch (kind) {
    case NX_ENTRY_SERVICE:
        return ".service";
    case NX_ENTRY_SOCKET:
        return ".socket";
    case NX_ENTRY_TIMER:
        return ".timer";
    case NX_ENTRY_TARGET:
        return ".target";
    default:
        return "unknown";
    }
}

/* A dependency without a type suffix means .service, as in systemd; an explicit
 * suffix must match the target's real type. Without this check `Requires=db`
 * and `Requires=db.timer` would both resolve to the same stem and a type error
 * would pass silently. */
static int wanted_kind(const char *raw)
{
    int kind = kind_of(raw);

    return kind == NX_ENTRY_NONE ? NX_ENTRY_SERVICE : kind;
}

static long find_entry(const nx_check_catalog *catalog, const char *name, int kind)
{
    size_t i;

    for (i = 0; i < catalog->count; i++) {
        if ((kind == NX_ENTRY_NONE || catalog->entries[i].kind == kind) &&
            strcmp(catalog->entries[i].name, name) == 0) {
            return (long)i;
        }
    }
    return -1;
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);

    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool add_entry(nx_check_catalog *catalog, const char *name, const char *file, int kind)
{
    nx_check_entry *entry;

    if (catalog->count >= NX_CHECK_UNIT_MAX) {
        return false;
    }
    entry = &catalog->entries[catalog->count++];
    copy_text(entry->name, sizeof(entry->name), name);
    copy_text(entry->file, sizeof(entry->file), file);
    entry->kind = kind;
    return true;
}

/* ------------------------------------------------------------ syntax pass */
static void check_one_file(nx_check_catalog *catalog, nx_check_report *report, const char *path,
                           const char *name, int kind)
{
    nx_unit_diag diag;
    char unit_name[NX_CHECK_NAME_MAX];

    report->files++;
    (void)snprintf(unit_name, sizeof(unit_name), "%s", name);
    memset(&diag, 0, sizeof(diag));
    if (kind == NX_ENTRY_SERVICE) {
        nx_unit unit;
        nx_unit_init(&unit);
        if (nx_unit_parse_file(path, &unit, &diag) != NX_OK) {
            if (unit.name[0] != '\0') {
                (void)snprintf(unit_name, sizeof(unit_name), "%s", unit.name);
            }
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit_name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        nx_check_service_unit(&unit, path, report);
        if (!add_entry(catalog, unit.name, path, kind)) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, 0, unit.name, "", "",
                               "too many unit files in one verification run",
                               "拆分目录或分批检查");
        }
        return;
    }
    if (kind == NX_ENTRY_SOCKET) {
        nx_socket_unit unit;
        memset(&unit, 0, sizeof(unit));
        if (nx_socket_unit_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit_name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        nx_check_socket_unit(&unit, path, report);
        if (!add_entry(catalog, unit.name, path, kind)) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, 0, unit.name, "", "",
                               "too many unit files in one verification run",
                               "拆分目录或分批检查");
        }
        return;
    }
    if (kind == NX_ENTRY_TARGET) {
        nx_unit unit;
        nx_unit_init(&unit);
        if (nx_target_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit_name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        nx_check_target_unit(&unit, path, report);
        if (!add_entry(catalog, name, path, kind)) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, 0, unit.name, "", "",
                               "too many unit files in one verification run",
                               "拆分目录或分批检查");
        }
        return;
    }
    {
        nx_timer_unit unit;
        memset(&unit, 0, sizeof(unit));
        if (nx_timer_unit_parse_file(path, &unit, &diag) != NX_OK) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, diag.line, unit_name, "", "",
                               nx_unit_diag_message(&diag), "按报错行修正该 Unit 文件");
            return;
        }
        nx_check_timer_unit(&unit, path, report);
        if (!add_entry(catalog, unit.name, path, kind)) {
            (void)nx_check_add(report, NX_CHECK_ERROR, path, 0, unit.name, "", "",
                               "too many unit files in one verification run",
                               "拆分目录或分批检查");
        }
    }
}

/* ------------------------------------------------------- cross-unit checks */
static void check_dep_names(nx_check_catalog *catalog, size_t index, const char *key,
                            char (*names)[NX_UNIT_NAME_MAX], size_t count)
{
    nx_check_report *report = catalog->report;
    const nx_check_entry *entry = &catalog->entries[index];
    size_t i;

    for (i = 0; i < count; i++) {
        char dep[NX_CHECK_NAME_MAX];
        int want;

        normalize_name(names[i], dep, sizeof(dep));
        if (strcmp(dep, entry->name) == 0 && wanted_kind(names[i]) == entry->kind) {
            continue; /* self reference reported per unit */
        }
        want = wanted_kind(names[i]);
        if (find_entry(catalog, dep, want) < 0) {
            long other = find_entry(catalog, dep, NX_ENTRY_NONE);

            if (other >= 0) {
                char msg[NX_CHECK_MSG_MAX];

                (void)snprintf(msg, sizeof(msg),
                               "dependency type mismatch: %s names a %s target but this "
                               "directory only has a %s unit with that name",
                               key, kind_suffix(want),
                               kind_suffix(catalog->entries[other].kind));
                (void)nx_check_add(report, NX_CHECK_ERROR, entry->file, 0, entry->name, "Unit",
                                   key, msg, "改用目标真实的类型后缀，或补上对应类型的 Unit");
            } else {
                (void)nx_check_add(report, NX_CHECK_ERROR, entry->file, 0, entry->name, "Unit",
                                   key, "dependency target has no unit file in this directory",
                                   "补齐目标 Unit，或改用运行时确实提供的名称");
            }
        } else if (strchr(dep, '@') != NULL) {
            (void)nx_check_add(report, NX_CHECK_WARNING, entry->file, 0, entry->name, "Unit",
                               key, "template unit reference is only matched literally",
                               "实例化 Unit 由运行时解析，本检查不展开模板");
        }
    }
}

/* Load the dependency fields of any supported unit type into one nx_unit.
 * Cross-unit checks must cover Socket/Timer/Target too; treating only
 * .service dependencies as real leaves broken references invisible. */
static bool load_unit_deps(const nx_check_entry *entry, nx_unit *unit)
{
    nx_unit_diag diag;

    nx_unit_init(unit);
    memset(&diag, 0, sizeof(diag));
    if (entry->kind == NX_ENTRY_SERVICE) {
        return nx_unit_parse_file(entry->file, unit, &diag) == NX_OK;
    }
    if (entry->kind == NX_ENTRY_TARGET) {
        return nx_target_parse_file(entry->file, unit, &diag) == NX_OK;
    }
    if (entry->kind == NX_ENTRY_SOCKET) {
        nx_socket_unit socket;
        memset(&socket, 0, sizeof(socket));
        if (nx_socket_unit_parse_file(entry->file, &socket, &diag) != NX_OK) {
            return false;
        }
        memcpy(unit->requires, socket.requires, sizeof(unit->requires));
        memcpy(unit->wants, socket.wants, sizeof(unit->wants));
        memcpy(unit->after, socket.after, sizeof(unit->after));
        memcpy(unit->before, socket.before, sizeof(unit->before));
        memcpy(unit->conflicts, socket.conflicts, sizeof(unit->conflicts));
        unit->requires_count = socket.requires_count;
        unit->wants_count = socket.wants_count;
        unit->after_count = socket.after_count;
        unit->before_count = socket.before_count;
        unit->conflicts_count = socket.conflicts_count;
        return true;
    }
    if (entry->kind == NX_ENTRY_TIMER) {
        nx_timer_unit timer;
        memset(&timer, 0, sizeof(timer));
        if (nx_timer_unit_parse_file(entry->file, &timer, &diag) != NX_OK) {
            return false;
        }
        memcpy(unit->requires, timer.requires, sizeof(unit->requires));
        memcpy(unit->wants, timer.wants, sizeof(unit->wants));
        memcpy(unit->after, timer.after, sizeof(unit->after));
        memcpy(unit->before, timer.before, sizeof(unit->before));
        memcpy(unit->conflicts, timer.conflicts, sizeof(unit->conflicts));
        unit->requires_count = timer.requires_count;
        unit->wants_count = timer.wants_count;
        unit->after_count = timer.after_count;
        unit->before_count = timer.before_count;
        unit->conflicts_count = timer.conflicts_count;
        return true;
    }
    return false;
}

static void check_dep_targets(nx_check_catalog *catalog, size_t index)
{
    nx_check_report *report = catalog->report;
    nx_unit unit;
    const nx_check_entry *entry = &catalog->entries[index];
    size_t i;

    if (!load_unit_deps(entry, &unit)) {
        return; /* already reported by the syntax pass */
    }
    check_dep_names(catalog, index, "Requires", unit.requires, unit.requires_count);
    check_dep_names(catalog, index, "Wants", unit.wants, unit.wants_count);
    check_dep_names(catalog, index, "After", unit.after, unit.after_count);
    check_dep_names(catalog, index, "Before", unit.before, unit.before_count);
    check_dep_names(catalog, index, "Conflicts", unit.conflicts, unit.conflicts_count);

    for (i = 0; i < unit.requires_count; i++) {
        size_t k;
        for (k = 0; k < unit.conflicts_count; k++) {
            char required[NX_CHECK_NAME_MAX];
            char conflicted[NX_CHECK_NAME_MAX];

            /* Compare normalised names: `foo` and `foo.service` are the same
             * target, so they must not escape the contradiction check. */
            normalize_name(unit.requires[i], required, sizeof(required));
            normalize_name(unit.conflicts[k], conflicted, sizeof(conflicted));
            if (strcmp(required, conflicted) == 0) {
                (void)nx_check_add(report, NX_CHECK_ERROR, entry->file, 0, entry->name, "Unit",
                                   "Conflicts", "same unit is both Required and Conflicted",
                                   "依赖与冲突互斥，删除其中一个");
            }
        }
    }
}

static void build_edges(nx_check_catalog *catalog, size_t index)
{
    nx_unit unit;
    const nx_check_entry *entry = &catalog->entries[index];
    size_t i;

    if (!load_unit_deps(entry, &unit)) {
        return;
    }
    for (i = 0; i < unit.after_count; i++) {
        char dep_name[NX_CHECK_NAME_MAX];
        long dep;

        normalize_name(unit.after[i], dep_name, sizeof(dep_name));
        dep = find_entry(catalog, dep_name, wanted_kind(unit.after[i]));
        if (dep >= 0 && (size_t)dep != index) {
            catalog->edges[(size_t)dep][index] = true; /* dependency starts first */
        }
    }
    for (i = 0; i < unit.before_count; i++) {
        char dep_name[NX_CHECK_NAME_MAX];
        long dep;

        normalize_name(unit.before[i], dep_name, sizeof(dep_name));
        dep = find_entry(catalog, dep_name, wanted_kind(unit.before[i]));
        if (dep >= 0 && (size_t)dep != index) {
            catalog->edges[index][(size_t)dep] = true;
        }
    }
}

static void report_cycle(nx_check_catalog *catalog, size_t depth, const char *closing)
{
    nx_check_report *report = catalog->report;
    const nx_check_entry *entry = &catalog->entries[catalog->path[0]];
    char text[NX_CHECK_MSG_MAX];
    size_t i;
    size_t used = 0;

    if (catalog->cycle_reported) {
        return;
    }
    catalog->cycle_reported = true;
    for (i = 0; i < depth && i < NX_CHECK_UNIT_MAX; i++) {
        catalog->settled[catalog->path[i]] = true;
    }
    for (i = 0; i < catalog->count; i++) {
        if (strcmp(catalog->entries[i].name, closing) == 0) {
            catalog->settled[i] = true;
        }
    }
    used = (size_t)snprintf(text, sizeof(text), "ordering cycle:");
    for (i = 0; i < depth && used + 4u < sizeof(text); i++) {
        used += (size_t)snprintf(text + used, sizeof(text) - used, " %s ->",
                                 catalog->entries[catalog->path[i]].name);
    }
    if (used + 4u < sizeof(text)) {
        (void)snprintf(text + used, sizeof(text) - used, " %s", closing);
    }
    (void)nx_check_add(report, NX_CHECK_ERROR, entry->file, 0, entry->name, "Unit", "After/Before",
                       text, "打破环中的一条 After/Before，顺序关系才能形成拓扑序");
}

static void dfs(nx_check_catalog *catalog, size_t node, size_t depth)
{
    size_t next;

    if (catalog->color[node] == 2 || catalog->cycle_reported) {
        return;
    }
    if (catalog->color[node] == 1) {
        report_cycle(catalog, depth, catalog->entries[node].name);
        return;
    }
    catalog->color[node] = 1;
    if (depth < NX_CHECK_UNIT_MAX) {
        catalog->path[depth] = (int)node;
    }
    for (next = 0; next < catalog->count; next++) {
        if (catalog->edges[node][next]) {
            dfs(catalog, next, depth + 1u);
        }
    }
    catalog->color[node] = 2;
}

/* Some GCC versions at -Og lose track of the aggregate zero initializer once
 * the unit is passed to the out-of-line parser, and report the already
 * initialized service array as maybe-uninitialized. The parsers memset the
 * whole unit as well, so keep the suppression local to this function. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
static void check_service_reference(nx_check_catalog *catalog, size_t index)
{
    nx_check_report *report = catalog->report;
    const nx_check_entry *entry = &catalog->entries[index];
    char service[NX_UNIT_NAME_MAX];
    nx_unit_diag diag;

    nx_socket_unit socket_unit = {0};
    nx_timer_unit timer_unit = {0};

    service[0] = '\0';
    memset(&diag, 0, sizeof(diag));
    socket_unit.service[0] = '\0';
    timer_unit.service[0] = '\0';
    if (entry->kind == NX_ENTRY_SOCKET) {
        if (nx_socket_unit_parse_file(entry->file, &socket_unit, &diag) != NX_OK) {
            return;
        }
        (void)snprintf(service, sizeof(service), "%s", socket_unit.service);
    } else {
        if (nx_timer_unit_parse_file(entry->file, &timer_unit, &diag) != NX_OK) {
            return;
        }
        (void)snprintf(service, sizeof(service), "%s", timer_unit.service);
    }
    if (service[0] == '\0') {
        return; /* reported as a missing target by the per-unit layer */
    }
    {
        char target[NX_CHECK_NAME_MAX];
        normalize_name(service, target, sizeof(target));
        if (find_entry(catalog, target, NX_ENTRY_SERVICE) >= 0) {
            return;
        }
    }
    (void)nx_check_add(report, NX_CHECK_ERROR, entry->file, 0, entry->name,
                       entry->kind == NX_ENTRY_SOCKET ? "Socket" : "Timer",
                       entry->kind == NX_ENTRY_SOCKET ? "Service" : "Unit",
                       "referenced service has no .service unit in this directory",
                       "补上目标服务的 .service 文件，避免激活时找不到服务");
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

void nx_check_dir(nx_check_report *report, const char *dir)
{
    DIR *d;
    struct dirent *ent;
    nx_check_catalog *catalog;
    size_t i;
    size_t pass;
    static nx_check_catalog scratch;

    if (report == NULL || dir == NULL) {
        return;
    }
    d = opendir(dir);
    if (d == NULL) {
        (void)nx_check_add(report, NX_CHECK_ERROR, dir, 0, "", "", "",
                           "cannot open unit directory", "确认目录存在且可读");
        return;
    }
    catalog = &scratch;
    memset(catalog, 0, sizeof(*catalog));
    catalog->report = report;
    while ((ent = readdir(d)) != NULL) {
        int kind = kind_of(ent->d_name);
        char path[NX_PATH_MAX];
        char name[NX_CHECK_NAME_MAX];
        size_t n;

        if (kind == NX_ENTRY_NONE) {
            continue;
        }
        if (snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name) >= (int)sizeof(path)) {
            (void)nx_check_add(report, NX_CHECK_ERROR, ent->d_name, 0, "", "", "",
                               "unit path too long for this checker", "缩短目录路径");
            continue;
        }
        n = strlen(ent->d_name);
        if (kind == NX_ENTRY_SERVICE) {
            n -= 8;
        } else if (kind == NX_ENTRY_SOCKET || kind == NX_ENTRY_TARGET) {
            n -= 7;
        } else {
            n -= 6;
        }
        if (n >= sizeof(name)) {
            n = sizeof(name) - 1u;
        }
        memcpy(name, ent->d_name, n);
        name[n] = '\0';
        check_one_file(catalog, report, path, name, kind);
    }
    closedir(d);

    for (i = 0; i < catalog->count; i++) {
        check_dep_targets(catalog, i);
        build_edges(catalog, i);
    }
    /* Report one cycle per set of nodes, then search again among the remaining
     * units: independent cycles are all reported, while cycles that share a
     * node are represented by the first report (docs/verify.md). */
    for (pass = 0; pass < NX_CHECK_UNIT_MAX; pass++) {
        catalog->cycle_reported = false;
        for (i = 0; i < catalog->count; i++) {
            if (!catalog->settled[i]) {
                catalog->color[i] = 0;
            }
        }
        for (i = 0; i < catalog->count; i++) {
            if (!catalog->settled[i] && catalog->color[i] == 0) {
                dfs(catalog, i, 0);
            }
        }
        if (!catalog->cycle_reported) {
            break;
        }
    }
    for (i = 0; i < catalog->count; i++) {
        if (catalog->entries[i].kind != NX_ENTRY_SERVICE) {
            check_service_reference(catalog, i);
        }
    }
}
