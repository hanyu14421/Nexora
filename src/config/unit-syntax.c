#define _POSIX_C_SOURCE 200809L

#include "nexora/config/unit_syntax.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    size_t n;

    if (diag == NULL) {
        return;
    }
    diag->line = line;
    n = strlen(message);
    if (n >= sizeof(diag->message)) {
        n = sizeof(diag->message) - 1u;
    }
    memcpy(diag->message, message, n);
    diag->message[n] = '\0';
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

static bool valid_section_name(const char *s)
{
    const char *p;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    for (p = s; *p != '\0'; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_')) {
            return false;
        }
    }
    return true;
}

static bool valid_key_name(const char *s)
{
    const char *p;

    if (s == NULL || !(isalpha((unsigned char)s[0]) || s[0] == '_')) {
        return false;
    }
    for (p = s; *p != '\0'; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_')) {
            return false;
        }
    }
    return true;
}

static bool valid_value_chars(const char *s)
{
    const unsigned char *p;

    for (p = (const unsigned char *)s; *p != '\0'; p++) {
        if ((*p < 0x20 && *p != '\t') || *p == 0x7f) {
            return false;
        }
    }
    return true;
}

bool nx_unit_stem_valid(const char *name)
{
    const char *p;

    if (name == NULL || name[0] == '\0' || name[0] == '.') {
        return false;
    }
    if (strlen(name) >= NX_UNIT_NAME_MAX) {
        return false;
    }
    for (p = name; *p != '\0'; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '-' || *p == '.' || *p == '@')) {
            return false;
        }
    }
    return true;
}

void nx_syntax_copy_value(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (dst == NULL || cap == 0) {
        return;
    }
    n = src == NULL ? 0 : strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    if (n > 0) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

void nx_syntax_reader_init(nx_syntax_reader *reader, char *text, size_t len)
{
    size_t skip = 0;

    if (reader == NULL) {
        return;
    }
    memset(reader, 0, sizeof(*reader));
    if (text == NULL) {
        return;
    }
    /* UTF-8 BOM is tolerated exactly once at byte zero; it is not part of a
     * directive and must not leak into the first section name. */
    if (len >= 3u && (unsigned char)text[0] == 0xef && (unsigned char)text[1] == 0xbb &&
        (unsigned char)text[2] == 0xbf) {
        skip = 3u;
    }
    reader->cursor = text + skip;
    reader->line = 1;
    reader->first = true;
}

nx_error nx_syntax_next(nx_syntax_reader *reader, nx_syntax_entry *entry, bool *has_entry,
                        nx_unit_diag *diag)
{
    if (reader == NULL || entry == NULL || has_entry == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *has_entry = false;
    for (;;) {
        char *s;
        char *eq;
        char *key;
        char *value;
        int line;

        if (reader->cursor == NULL || *reader->cursor == '\0') {
            return NX_OK;
        }
        s = reader->cursor;
        line = reader->line++;
        {
            char *nl = strchr(s, '\n');

            if (nl != NULL) {
                *nl = '\0';
                reader->cursor = nl + 1;
            } else {
                reader->cursor = s + strlen(s);
            }
        }
        {
            char *cr = strchr(s, '\r');
            if (cr != NULL) {
                *cr = '\0';
            }
        }
        s = trim(s);
        if (s[0] == '\0' || s[0] == '#' || s[0] == ';') {
            continue;
        }
        memset(entry, 0, sizeof(*entry));
        entry->line = line;
        if (s[0] == '[') {
            size_t n = strlen(s);
            char name[NX_SYNTAX_SECTION_MAX];
            size_t name_len;

            if (n < 3u || s[n - 1] != ']') {
                diag_set(diag, line, "malformed section header");
                return NX_ERR_PARSE;
            }
            name_len = n - 2u;
            if (name_len >= sizeof(name)) {
                diag_set(diag, line, "section name too long");
                return NX_ERR_PARSE;
            }
            memcpy(name, s + 1, name_len);
            name[name_len] = '\0';
            if (!valid_section_name(name)) {
                diag_set(diag, line,
                         "invalid section name (letters, digits and '_' only)");
                return NX_ERR_PARSE;
            }
            (void)snprintf(entry->section, sizeof(entry->section), "%s", name);
            (void)snprintf(reader->current_section, sizeof(reader->current_section), "%s",
                           name);
            entry->kind = NX_SYNTAX_SECTION;
            *has_entry = true;
            return NX_OK;
        }
        eq = strchr(s, '=');
        if (eq == NULL) {
            diag_set(diag, line, "expected Key=Value");
            return NX_ERR_PARSE;
        }
        *eq = '\0';
        key = trim(s);
        value = trim(eq + 1);
        if (!valid_key_name(key)) {
            diag_set(diag, line,
                     "invalid directive name (must start with a letter or '_' and contain "
                     "only letters, digits and '_')");
            return NX_ERR_PARSE;
        }
        if (strlen(key) >= sizeof(entry->key)) {
            diag_set(diag, line, "directive name too long");
            return NX_ERR_PARSE;
        }
        if (strlen(value) >= sizeof(entry->value)) {
            diag_set(diag, line, "directive value too long (limit 511 bytes)");
            return NX_ERR_PARSE;
        }
        if (!valid_value_chars(value)) {
            diag_set(diag, line, "directive value contains a control character");
            return NX_ERR_PARSE;
        }
        if (reader->current_section[0] == '\0') {
            diag_set(diag, line, "directive outside a section");
            return NX_ERR_PARSE;
        }
        (void)snprintf(entry->key, sizeof(entry->key), "%s", key);
        (void)snprintf(entry->value, sizeof(entry->value), "%s", value);
        (void)snprintf(entry->section, sizeof(entry->section), "%s",
                       reader->current_section);
        entry->kind = NX_SYNTAX_DIRECTIVE;
        *has_entry = true;
        return NX_OK;
    }
}
