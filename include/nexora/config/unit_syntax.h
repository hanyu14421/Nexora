/* Shared INI-style lexical layer for every Nexora Unit type.
 *
 * Service, Socket and Timer files use the same line grammar:
 *
 *   file       = *line
 *   line       = blank / comment / section / directive
 *   section    = "[" name "]" newline
 *   directive  = key "=" value newline
 *
 * The type-specific parsers own sections, keys and value semantics. This
 * layer owns only the shared structure so all three types accept the same
 * BOM/CRLF/comment rules and report the same syntax errors with line numbers.
 * It never silently ignores a malformed line.
 */
#ifndef NEXORA_CONFIG_UNIT_SYNTAX_H
#define NEXORA_CONFIG_UNIT_SYNTAX_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_SYNTAX_SECTION_MAX 16
#define NX_SYNTAX_KEY_MAX 64
#define NX_SYNTAX_VALUE_MAX 512

typedef enum {
    NX_SYNTAX_SECTION = 0,
    NX_SYNTAX_DIRECTIVE
} nx_syntax_entry_kind;

typedef struct {
    nx_syntax_entry_kind kind;
    int line;
    char section[NX_SYNTAX_SECTION_MAX];
    char key[NX_SYNTAX_KEY_MAX];
    char value[NX_SYNTAX_VALUE_MAX];
} nx_syntax_entry;

typedef struct {
    char *cursor;
    char *end;
    int line;
    bool first;
    char current_section[NX_SYNTAX_SECTION_MAX];
} nx_syntax_reader;

/* `text` must stay alive while the reader is in use; the reader may split
 * lines in place. `len` is the authoritative byte length and is never
 * recomputed with strlen(). Embedded NUL bytes are rejected by the lexer. */
void nx_syntax_reader_init(nx_syntax_reader *reader, char *text, size_t len);

/* Read the next meaningful line. Returns NX_OK with *has_entry=true for a
 * section or directive, NX_OK with *has_entry=false at end of input, or
 * NX_ERR_PARSE with the failing line in `diag`. Blank lines and whole-line
 * comments are skipped but still advance the line counter. */
nx_error nx_syntax_next(nx_syntax_reader *reader, nx_syntax_entry *entry, bool *has_entry,
                        nx_unit_diag *diag);

/* Unit name/file stem rule shared by all types: non-empty, not starting with
 * '.', characters [A-Za-z0-9_.@-]. */
bool nx_unit_stem_valid(const char *name);

/* Bounded copy used by value handlers. Unlike snprintf("%s") this does not
 * make the compiler assume the 512-byte lexer buffer can overflow a shorter
 * destination before the caller's own length check runs. */
void nx_syntax_copy_value(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CONFIG_UNIT_SYNTAX_H */
