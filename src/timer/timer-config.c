#define _POSIX_C_SOURCE 200809L

#include "nexora/timer/timer.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nexora/common/io.h"

#define NX_TIMER_TEXT_MAX 32768

typedef struct {
    bool persistent;
    bool accuracy;
    bool service;
    bool description;
    bool randomized;
    bool fixed_random;
    bool remain;
    bool clock_change;
    bool timezone_change;
    bool wake;
} timer_seen;

typedef enum { TIMER_SECTION_NONE = 0, TIMER_SECTION_UNIT, TIMER_SECTION_TIMER } timer_section;

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = line;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
}

static char *trim(char *s)
{
    char *end;

    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) {
        end--;
    }
    *end = '\0';
    return s;
}

static bool valid_name(const char *s)
{
    const char *p;

    if (s == NULL || s[0] == '\0' || s[0] == '.') {
        return false;
    }
    for (p = s; *p != '\0'; p++) {
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-' && *p != '.') {
            return false;
        }
    }
    return true;
}

static bool parse_duration(const char *s, uint64_t *out)
{
    char *end = NULL;
    unsigned long long value;
    uint64_t mult = 1000000ULL;
    size_t len;

    if (s == NULL || *s == '\0' || *s == '-') {
        return false;
    }
    value = strtoull(s, &end, 10);
    if (end == s) {
        return false;
    }
    len = strlen(end);
    if (len == 0) {
        mult = 1000000ULL; /* bare value = seconds */
    } else if (strcmp(end, "us") == 0) {
        mult = 1;
    } else if (strcmp(end, "ms") == 0) {
        mult = 1000;
    } else if (strcmp(end, "s") == 0 || strcmp(end, "sec") == 0) {
        mult = 1000000ULL;
    } else if (strcmp(end, "m") == 0 || strcmp(end, "min") == 0) {
        mult = 60ULL * 1000000ULL;
    } else if (strcmp(end, "h") == 0 || strcmp(end, "hr") == 0) {
        mult = 3600ULL * 1000000ULL;
    } else if (strcmp(end, "d") == 0) {
        mult = 86400ULL * 1000000ULL;
    } else if (strcmp(end, "w") == 0) {
        mult = 604800ULL * 1000000ULL;
    } else {
        return false;
    }
    if (value > UINT64_MAX / mult) {
        return false;
    }
    *out = (uint64_t)value * mult;
    return true;
}

static bool parse_bool(const char *s, bool *out)
{
    if (strcmp(s, "yes") == 0 || strcmp(s, "true") == 0 || strcmp(s, "1") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "no") == 0 || strcmp(s, "false") == 0 || strcmp(s, "0") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool add_trigger(nx_timer_unit *unit, nx_timer_trigger_kind kind, uint64_t offset,
                        const nx_calendar *cal, nx_unit_diag *diag, int line)
{
    if (unit->trigger_count >= NX_TIMER_TRIGGER_MAX) {
        if (diag != NULL) {
            diag->line = line;
            (void)snprintf(diag->message, sizeof(diag->message),
                           "too many timer triggers (limit %d)", NX_TIMER_TRIGGER_MAX);
        }
        return false;
    }
    unit->triggers[unit->trigger_count].kind = kind;
    unit->triggers[unit->trigger_count].offset_us = offset;
    if (cal != NULL) {
        unit->triggers[unit->trigger_count].calendar = *cal;
    }
    unit->trigger_count++;
    return true;
}

static nx_error parse_text(char *text, const char *source, nx_timer_unit *unit,
                           nx_unit_diag *diag)
{
    char *save = NULL;
    char *line;
    int lineno = 0;
    timer_section section = TIMER_SECTION_NONE;
    timer_seen seen;
    nx_unit_diag cal_diag;
    bool seen_boot = false;
    bool seen_startup = false;
    bool seen_active = false;
    bool seen_unit_active = false;
    bool seen_unit_inactive = false;
    bool seen_calendar = false;

    (void)source;
    memset(&seen, 0, sizeof(seen));
    for (line = strtok_r(text, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
        char *s;
        char *eq;
        char *key;
        char *value;

        lineno++;
        if (strchr(line, '\r') != NULL) {
            *strchr(line, '\r') = '\0';
        }
        s = trim(line);
        if (s[0] == '\0' || s[0] == '#' || s[0] == ';') {
            continue;
        }
        if (s[0] == '[') {
            size_t n = strlen(s);
            if (n < 3 || s[n - 1] != ']') {
                diag_set(diag, lineno, "malformed section header");
                return NX_ERR_PARSE;
            }
            s[n - 1] = '\0';
            if (strcmp(s + 1, "Timer") == 0) {
                section = TIMER_SECTION_TIMER;
            } else if (strcmp(s + 1, "Unit") == 0) {
                section = TIMER_SECTION_UNIT;
            } else {
                diag_set(diag, lineno, "unsupported section (supported: [Unit], [Timer])");
                return NX_ERR_PARSE;
            }
            continue;
        }
        eq = strchr(s, '=');
        if (eq == NULL) {
            diag_set(diag, lineno, "expected Key=Value");
            return NX_ERR_PARSE;
        }
        *eq = '\0';
        key = trim(s);
        value = trim(eq + 1);
        if (section == TIMER_SECTION_UNIT) {
            if (strcmp(key, "Description") == 0) {
                if (seen.description || value[0] == '\0' ||
                    strlen(value) >= sizeof(unit->description)) {
                    diag_set(diag, lineno, "invalid or duplicate Description");
                    return NX_ERR_PARSE;
                }
                seen.description = true;
                (void)snprintf(unit->description, sizeof(unit->description), "%s", value);
                continue;
            }
            {
                char msg[160];
                (void)snprintf(msg, sizeof(msg), "unsupported [Unit] directive '%s'", key);
                diag_set(diag, lineno, msg);
                return NX_ERR_PARSE;
            }
        }
        if (section != TIMER_SECTION_TIMER) {
            diag_set(diag, lineno, "directive outside a section");
            return NX_ERR_PARSE;
        }
        if (strcmp(key, "OnBootSec") == 0 || strcmp(key, "OnStartupSec") == 0 ||
            strcmp(key, "OnActiveSec") == 0 || strcmp(key, "OnUnitActiveSec") == 0 ||
            strcmp(key, "OnUnitInactiveSec") == 0) {
            uint64_t offset = 0;
            nx_timer_trigger_kind kind;
            if (!parse_duration(value, &offset)) {
                diag_set(diag, lineno, "invalid duration directive");
                return NX_ERR_PARSE;
            }
            if (strcmp(key, "OnBootSec") == 0) {
                kind = NX_TIMER_TRIGGER_BOOT;
                if (!seen_boot) {
                    unit->boot_us = offset;
                    unit->has_boot = true;
                    seen_boot = true;
                }
            } else if (strcmp(key, "OnStartupSec") == 0) {
                kind = NX_TIMER_TRIGGER_STARTUP;
                if (!seen_startup) {
                    unit->startup_us = offset;
                    unit->has_startup = true;
                    seen_startup = true;
                }
            } else if (strcmp(key, "OnActiveSec") == 0) {
                kind = NX_TIMER_TRIGGER_ACTIVE;
                if (!seen_active) {
                    unit->active_us = offset;
                    unit->has_active = true;
                    seen_active = true;
                }
            } else if (strcmp(key, "OnUnitActiveSec") == 0) {
                kind = NX_TIMER_TRIGGER_UNIT_ACTIVE;
                if (!seen_unit_active) {
                    unit->unit_active_us = offset;
                    unit->has_unit_active = true;
                    seen_unit_active = true;
                }
            } else {
                kind = NX_TIMER_TRIGGER_UNIT_INACTIVE;
                if (!seen_unit_inactive) {
                    unit->unit_inactive_us = offset;
                    unit->has_unit_inactive = true;
                    seen_unit_inactive = true;
                }
            }
            if (!add_trigger(unit, kind, offset, NULL, diag, lineno)) {
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (strcmp(key, "OnCalendar") == 0) {
            nx_calendar cal;
            memset(&cal, 0, sizeof(cal));
            memset(&cal_diag, 0, sizeof(cal_diag));
            if (unit->calendar_count >= NX_TIMER_CALENDAR_MAX) {
                diag_set(diag, lineno, "too many OnCalendar entries (limit 8)");
                return NX_ERR_PARSE;
            }
            if (nx_calendar_parse(value, &cal, &cal_diag) != NX_OK) {
                diag_set(diag, lineno, nx_unit_diag_message(&cal_diag));
                return NX_ERR_PARSE;
            }
            if (!add_trigger(unit, NX_TIMER_TRIGGER_CALENDAR, 0, &cal, diag, lineno)) {
                return NX_ERR_PARSE;
            }
            if (!seen_calendar) {
                unit->calendar = cal;
                (void)snprintf(unit->calendar_text, sizeof(unit->calendar_text), "%s", value);
                seen_calendar = true;
            }
            unit->calendars[unit->calendar_count] = cal;
            unit->calendar_count++;
            unit->calendar_set = true;
            continue;
        }
        if (strcmp(key, "OnClockChange") == 0) {
            if (seen.clock_change || !parse_bool(value, &unit->on_clock_change)) {
                diag_set(diag, lineno, "invalid or duplicate OnClockChange");
                return NX_ERR_PARSE;
            }
            seen.clock_change = true;
            if (unit->on_clock_change &&
                !add_trigger(unit, NX_TIMER_TRIGGER_CLOCK_CHANGE, 0, NULL, diag, lineno)) {
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (strcmp(key, "OnTimezoneChange") == 0) {
            if (seen.timezone_change || !parse_bool(value, &unit->on_timezone_change)) {
                diag_set(diag, lineno, "invalid or duplicate OnTimezoneChange");
                return NX_ERR_PARSE;
            }
            seen.timezone_change = true;
            if (unit->on_timezone_change &&
                !add_trigger(unit, NX_TIMER_TRIGGER_TIMEZONE_CHANGE, 0, NULL, diag, lineno)) {
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (strcmp(key, "Persistent") == 0) {
            if (seen.persistent || !parse_bool(value, &unit->persistent)) {
                diag_set(diag, lineno, "invalid or duplicate Persistent");
                return NX_ERR_PARSE;
            }
            seen.persistent = true;
            continue;
        }
        if (strcmp(key, "AccuracySec") == 0) {
            if (seen.accuracy || !parse_duration(value, &unit->accuracy_us)) {
                diag_set(diag, lineno, "invalid or duplicate AccuracySec");
                return NX_ERR_PARSE;
            }
            seen.accuracy = true;
            continue;
        }
        if (strcmp(key, "RandomizedDelaySec") == 0) {
            if (seen.randomized || !parse_duration(value, &unit->randomized_delay_us)) {
                diag_set(diag, lineno, "invalid or duplicate RandomizedDelaySec");
                return NX_ERR_PARSE;
            }
            seen.randomized = true;
            continue;
        }
        if (strcmp(key, "FixedRandomDelay") == 0) {
            if (seen.fixed_random || !parse_bool(value, &unit->fixed_random_delay)) {
                diag_set(diag, lineno, "invalid or duplicate FixedRandomDelay");
                return NX_ERR_PARSE;
            }
            seen.fixed_random = true;
            continue;
        }
        if (strcmp(key, "RemainAfterElapse") == 0) {
            if (seen.remain || !parse_bool(value, &unit->remain_after_elapse)) {
                diag_set(diag, lineno, "invalid or duplicate RemainAfterElapse");
                return NX_ERR_PARSE;
            }
            seen.remain = true;
            continue;
        }
        if (strcmp(key, "WakeSystem") == 0) {
            bool v = false;
            if (seen.wake || !parse_bool(value, &v)) {
                diag_set(diag, lineno, "invalid or duplicate WakeSystem");
                return NX_ERR_PARSE;
            }
            seen.wake = true;
            if (v) {
                diag_set(diag, lineno, "WakeSystem=yes is unsupported (requires RTC wakeup privileges)");
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (strcmp(key, "Unit") == 0) {
            char tmp[NX_TIMER_NAME_MAX];
            size_t n;
            if (seen.service || !valid_name(value) || strlen(value) >= sizeof(tmp)) {
                diag_set(diag, lineno, "invalid or duplicate Unit");
                return NX_ERR_PARSE;
            }
            (void)snprintf(tmp, sizeof(tmp), "%s", value);
            n = strlen(tmp);
            if (n > 8 && strcmp(tmp + n - 8, ".service") == 0) {
                tmp[n - 8] = '\0';
            }
            (void)snprintf(unit->service, sizeof(unit->service), "%s", tmp);
            seen.service = true;
            continue;
        }
        {
            char msg[160];
            (void)snprintf(msg, sizeof(msg), "unsupported [Timer] directive '%s'", key);
            diag_set(diag, lineno, msg);
            return NX_ERR_PARSE;
        }
    }
    if (unit->trigger_count == 0) {
        diag_set(diag, 0, "missing OnBootSec/OnStartupSec/OnActiveSec/OnUnitActiveSec/"
                          "OnUnitInactiveSec/OnCalendar/OnClockChange/OnTimezoneChange");
        return NX_ERR_PARSE;
    }
    if (unit->persistent && unit->calendar_count == 0) {
        diag_set(diag, 0, "Persistent=yes requires OnCalendar");
        return NX_ERR_PARSE;
    }
    return NX_OK;
}

static void name_from_path(const char *path, char *name, size_t cap)
{
    const char *base = strrchr(path, '/');
    size_t len;

    base = base == NULL ? path : base + 1;
    len = strlen(base);
    if (len > 6 && strcmp(base + len - 6, ".timer") == 0) {
        len -= 6;
    }
    if (len >= cap) {
        len = cap - 1;
    }
    memcpy(name, base, len);
    name[len] = '\0';
}

const char *nx_timers_error(const nx_timers *timers)
{
    return timers == NULL ? "" : timers->last_error;
}

void nx_timers_init(nx_timers *timers)
{
    if (timers != NULL) {
        memset(timers, 0, sizeof(*timers));
    }
}

nx_error nx_timer_unit_parse_file(const char *path, nx_timer_unit *unit, nx_unit_diag *diag)
{
    char text[NX_TIMER_TEXT_MAX];
    size_t len = 0;
    char name[NX_TIMER_NAME_MAX];
    nx_error err;

    if (diag != NULL) {
        diag->line = 0;
        diag->message[0] = '\0';
    }
    if (path == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    name_from_path(path, name, sizeof(name));
    if (!valid_name(name)) {
        diag_set(diag, 0, "invalid timer file name");
        return NX_ERR_PARSE;
    }
    err = nx_io_read_file(NULL, path, text, sizeof(text), &len);
    if (err != NX_OK) {
        diag_set(diag, 0, "cannot read timer file");
        return err;
    }
    memset(unit, 0, sizeof(*unit));
    (void)snprintf(unit->name, sizeof(unit->name), "%s", name);
    (void)snprintf(unit->service, sizeof(unit->service), "%s", name);
    unit->accuracy_us = 60ULL * 1000000ULL;
    return parse_text(text, path, unit, diag);
}

void nx_timers_set_state_dir(nx_timers *timers, const char *dir)
{
    if (timers == NULL) {
        return;
    }
    if (dir == NULL || dir[0] == '\0') {
        timers->state_dir_set = false;
        timers->state_dir[0] = '\0';
        return;
    }
    (void)snprintf(timers->state_dir, sizeof(timers->state_dir), "%s", dir);
    timers->state_dir_set = true;
}

nx_error nx_timers_load_dir(nx_timers *timers, const char *dir, nx_unit_diag *diag)
{
    DIR *d;
    struct dirent *ent;
    char path[NX_TIMER_PATH_MAX];

    if (timers == NULL || dir == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_timers_init(timers);
    d = opendir(dir);
    if (d == NULL) {
        diag_set(diag, 0, "cannot open timer directory");
        return NX_ERR_IO;
    }
    while ((ent = readdir(d)) != NULL) {
        size_t n = strlen(ent->d_name);
        size_t i;

        if (n <= 6 || strcmp(ent->d_name + n - 6, ".timer") != 0) {
            continue;
        }
        if (timers->unit_count >= NX_TIMER_MAX) {
            closedir(d);
            diag_set(diag, 0, "too many timer units (limit 8)");
            return NX_ERR_PARSE;
        }
        (void)snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (nx_timer_unit_parse_file(path, &timers->units[timers->unit_count], diag) != NX_OK) {
            char msg[300];
            int line = diag == NULL ? 0 : diag->line;
            (void)snprintf(msg, sizeof(msg), "%s: %s", ent->d_name, nx_unit_diag_message(diag));
            diag_set(diag, line, msg);
            closedir(d);
            return NX_ERR_PARSE;
        }
        for (i = 0; i < timers->unit_count; i++) {
            if (strcmp(timers->units[i].name, timers->units[timers->unit_count].name) == 0) {
                closedir(d);
                diag_set(diag, 0, "duplicate timer unit name");
                return NX_ERR_PARSE;
            }
        }
        timers->unit_count++;
    }
    closedir(d);
    return NX_OK;
}
