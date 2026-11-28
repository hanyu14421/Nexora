/* Conservative syntax repair for Unit files.
 *
 * The accepted language is deliberately small. This fixer only touches
 * structure the parser would otherwise reject or normalise identically:
 * section/directive name casing, one-character name typos, the separator and
 * line endings. It never removes duplicates, adds missing directives or edits
 * values, because those choices would change behaviour rather than spelling.
 */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "check-fix-internal.h"
#include "nexora/check/fix.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const char *const unit_keys[] = {
    "Description", "Requires", "Wants", "After", "Before", "Conflicts",
};
static const char *const service_keys[] = {
    "Type", "ExecStart", "ExecStop", "ExecReload", "Environment", "WorkingDirectory",
    "Umask", "RunInCgroup", "Restart", "RestartSec", "TimeoutStartSec",
    "TimeoutStopSec", "StartLimitBurst", "StartLimitIntervalSec",
};
static const char *const lifecycle_keys[] = {"Kind", "Ready"};
static const char *const socket_keys[] = {
    "ListenStream", "ListenDatagram", "Backlog", "SocketMode", "Service", "FdHolder",
    "FdHolderId", "LogDirectory", "Accept", "MaxConnections", "Handoff",
    "FileDescriptorName", "ReusePort", "KeepAlive", "NoDelay", "FreeBind",
    "Broadcast", "BindIPv6Only",
};
static const char *const timer_keys[] = {
    "OnBootSec", "OnStartupSec", "OnActiveSec", "OnUnitActiveSec", "OnUnitInactiveSec",
    "OnCalendar", "OnClockChange", "OnTimezoneChange", "Persistent", "AccuracySec",
    "RandomizedDelaySec", "FixedRandomDelay", "RemainAfterElapse", "WakeSystem", "Unit",
};

#define KEYS(a) a, sizeof(a) / sizeof((a)[0])

static const nx_section_spec sections[] = {
    {"Unit", KEYS(unit_keys)},
    {"Service", KEYS(service_keys)},
    {"Lifecycle", KEYS(lifecycle_keys)},
    {"Socket", KEYS(socket_keys)},
    {"Timer", KEYS(timer_keys)},
};

static bool ci_equal(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* True for a case-insensitive edit distance of exactly one, including a
 * swapped adjacent pair. Used only when the target is unique. */
static bool one_edit_away(const char *a, const char *b)
{
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t i = 0;

    if (la > lb) {
        const char *tmp = a;
        size_t lt = la;
        a = b;
        b = tmp;
        la = lb;
        lb = lt;
    }
    if (lb - la > 1u) {
        return false;
    }
    while (i < la && tolower((unsigned char)a[i]) == tolower((unsigned char)b[i])) {
        i++;
    }
    if (la == lb) {
        if (i == la) {
            return true;
        }
        if (i + 1u < la && tolower((unsigned char)a[i]) == tolower((unsigned char)b[i + 1u]) &&
            tolower((unsigned char)a[i + 1u]) == tolower((unsigned char)b[i])) {
            size_t j = i + 2u;
            while (j < la && tolower((unsigned char)a[j]) == tolower((unsigned char)b[j])) {
                j++;
            }
            return j == la;
        }
        {
            size_t j = i + 1u;
            while (j < la && tolower((unsigned char)a[j]) == tolower((unsigned char)b[j])) {
                j++;
            }
            return j == la;
        }
    }
    /* b has one extra character at i. */
    while (i < la && tolower((unsigned char)a[i]) == tolower((unsigned char)b[i + 1u])) {
        i++;
    }
    return i == la;
}

static const nx_section_spec *find_section(const char *name, bool *typo)
{
    size_t i;
    const nx_section_spec *candidate = NULL;
    size_t count = 0;

    *typo = false;
    for (i = 0; i < sizeof(sections) / sizeof(sections[0]); i++) {
        if (strcmp(sections[i].name, name) == 0) {
            return &sections[i];
        }
    }
    for (i = 0; i < sizeof(sections) / sizeof(sections[0]); i++) {
        if (ci_equal(sections[i].name, name)) {
            *typo = true;
            return &sections[i];
        }
    }
    for (i = 0; i < sizeof(sections) / sizeof(sections[0]); i++) {
        if (one_edit_away(sections[i].name, name)) {
            candidate = &sections[i];
            count++;
        }
    }
    if (count == 1u) {
        *typo = true;
        return candidate;
    }
    return NULL;
}

static const char *find_key(const nx_section_spec *section, const char *key, bool *typo)
{
    size_t i;
    const char *candidate = NULL;
    size_t count = 0;

    *typo = false;
    if (section == NULL) {
        return NULL;
    }
    for (i = 0; i < section->key_count; i++) {
        if (strcmp(section->keys[i], key) == 0) {
            return section->keys[i];
        }
    }
    for (i = 0; i < section->key_count; i++) {
        if (ci_equal(section->keys[i], key)) {
            *typo = true;
            return section->keys[i];
        }
    }
    for (i = 0; i < section->key_count; i++) {
        if (one_edit_away(section->keys[i], key)) {
            candidate = section->keys[i];
            count++;
        }
    }
    if (count == 1u) {
        *typo = true;
        return candidate;
    }
    return NULL;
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

/* Return the offset of the delimiter, its byte length, and whether it was a
 * colon. Full-width '=' and ':' are accepted as structural mistakes. */
static bool find_separator(const char *s, size_t *at, size_t *len, bool *colon)
{
    size_t i;

    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] == '=') {
            *at = i;
            *len = 1u;
            *colon = false;
            return true;
        }
        if (s[i] == ':') {
            *at = i;
            *len = 1u;
            *colon = true;
            return true;
        }
        if (s[i + 1u] != '\0' && s[i + 2u] != '\0' &&
            (unsigned char)s[i] == 0xef && (unsigned char)s[i + 1u] == 0xbc) {
            if ((unsigned char)s[i + 2u] == 0x9d) { /* ＝ */
                *at = i;
                *len = 3u;
                *colon = false;
                return true;
            }
            if ((unsigned char)s[i + 2u] == 0x9a) { /* ： */
                *at = i;
                *len = 3u;
                *colon = true;
                return true;
            }
        }
    }
    return false;
}

/* Rewrite one line if it is structurally recognisable. A typo can grow to its
 * canonical name, so callers must leave at least NX_FIX_REASON_MAX bytes of
 * headroom beyond the original line. */
bool nx_fix_line(const char *line, const nx_section_spec **current, char *out, size_t cap,
                 char *reason, size_t reason_cap)
{
    char buf[NX_FIX_NAME_MAX * 4u];
    char section_line[NX_FIX_NAME_MAX * 4u];
    char *trimmed;
    size_t n = strlen(line);

    if (n >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, line, n + 1u);
    trimmed = trim(buf);
    if (trimmed[0] == '\0' || trimmed[0] == '#' || trimmed[0] == ';') {
        return false;
    }

    if (trimmed[0] == '[') {
        bool typo;
        const nx_section_spec *spec;
        char *close;
        char *name;
        size_t i;
        size_t j = 0;

        /* A section header always ends the previous context, even if the new
         * one is unknown: never reinterpret following keys under an older
         * section. */
        *current = NULL;
        /* Normalise full-width brackets into a side buffer. Editing the line
         * in place would truncate it at the first three-byte replacement. */
        for (i = 0; trimmed[i] != '\0'; i++) {
            if ((unsigned char)trimmed[i] == 0xef && (unsigned char)trimmed[i + 1u] == 0xbc &&
                (unsigned char)trimmed[i + 2u] == 0x9b) { /* ［ */
                if (j + 1u >= sizeof(section_line)) {
                    return false;
                }
                section_line[j++] = '[';
                i += 2u;
            } else if ((unsigned char)trimmed[i] == 0xef &&
                       (unsigned char)trimmed[i + 1u] == 0xbc &&
                       (unsigned char)trimmed[i + 2u] == 0x9d) { /* ］ */
                if (j + 1u >= sizeof(section_line)) {
                    return false;
                }
                section_line[j++] = ']';
                i += 2u;
            } else {
                if (j + 1u >= sizeof(section_line)) {
                    return false;
                }
                section_line[j++] = trimmed[i];
            }
        }
        section_line[j] = '\0';
        trimmed = trim(section_line);
        if (trimmed[0] != '[') {
            return false;
        }
        close = strchr(trimmed + 1, ']');
        if (close == NULL || *trim(close + 1) != '\0') {
            return false;
        }
        *close = '\0';
        name = trim(trimmed + 1);
        spec = find_section(name, &typo);
        if (spec == NULL) {
            return false;
        }
        (void)snprintf(out, cap, "[%s]", spec->name);
        *current = spec;
        if (typo) {
            (void)snprintf(reason, reason_cap, "section typo '%s' -> [%s]", name, spec->name);
        } else {
            (void)snprintf(reason, reason_cap, "section case -> [%s]", spec->name);
        }
        return true;
    }

    {
        size_t at;
        size_t len;
        bool colon;
        char *key;
        char *value;
        bool typo;
        const char *canonical;

        if (!find_separator(trimmed, &at, &len, &colon)) {
            return false;
        }
        trimmed[at] = '\0';
        key = trim(trimmed);
        if (key[0] == '\0') {
            return false;
        }
        canonical = find_key(*current, key, &typo);
        if (canonical == NULL) {
            return false;
        }
        value = trim(trimmed + at + len);
        (void)snprintf(out, cap, "%s=%s", canonical, value);
        if (typo) {
            (void)snprintf(reason, reason_cap, "directive typo '%s' -> %s", key, canonical);
        } else if (colon) {
            (void)snprintf(reason, reason_cap, "separator ':' -> '='");
        } else {
            (void)snprintf(reason, reason_cap, "normalized %s= formatting", canonical);
        }
        return true;
    }
}

