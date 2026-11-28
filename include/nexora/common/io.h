/* Read-only filesystem probes used by every detection module.
 *
 * All paths are resolved under an optional "root" prefix so that fixture
 * trees can be injected in unit tests. When root is NULL or "" the real
 * filesystem is used. Nothing in this layer writes, mounts or chmods.
 */
#ifndef NEXORA_COMMON_IO_H
#define NEXORA_COMMON_IO_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_PATH_MAX 4096
#define NX_VALUE_MAX 512

/* Read a whole file into buf (NUL terminated). Returns NX_ERR_OVERFLOW when
 * the buffer filled before EOF, so callers never parse a truncated prefix. */
nx_error nx_io_read_file(const char *root, const char *path, char *buf, size_t cap,
                         size_t *out_len);

/* Same as nx_io_read_file, but *truncated reports whether more bytes were
 * available than fit in buf instead of returning NX_ERR_OVERFLOW. Callers that
 * only need readability may ignore truncation explicitly. */
nx_error nx_io_read_file_ex(const char *root, const char *path, char *buf, size_t cap,
                            size_t *out_len, bool *truncated);

/* Read a file and keep only the first line, trimmed of whitespace. */
nx_error nx_io_read_first_line(const char *root, const char *path, char *buf, size_t cap);

/* Read a symlink target. A plain regular file is accepted as a synthetic
 * stand-in whose content is the target (used by test fixtures, which cannot
 * always carry symlinks through every transport). */
nx_error nx_io_read_link(const char *root, const char *path, char *buf, size_t cap);

/* Path existence check. Returns false if the parent path is unreadable. */
bool nx_io_exists(const char *root, const char *path);

/* Three-state existence probe: DETECTED (present), NOT_DETECTED (absent),
 * INACCESSIBLE (EACCES/EPERM), ERROR (any other failure). Never conflates
 * "cannot look" with "not there". */
nx_status nx_io_probe_exists(const char *root, const char *path);

/* Look up KEY in a NUL separated environment block such as
 * /proc/1/environ. Returns NX_ERR_NOT_FOUND when the file was readable but
 * the key is absent, NX_ERR_PERMISSION when the block could not be read. */
nx_error nx_io_lookup_environ(const char *root, const char *path, const char *key, char *buf,
                              size_t cap);

/* Look up KEY=value in a KEY=VALUE text file (os-release, status, ...).
 * Empty values are reported as NX_ERR_NOT_FOUND. */
nx_error nx_io_lookup_keyvalue(const char *text, const char *key, char *buf, size_t cap);

/* Extract value of "Key:" style /proc/<pid>/status lines. */
nx_error nx_io_lookup_status_field(const char *text, const char *field, char *buf, size_t cap);

/* Number of whitespace separated tokens after "NSpid:" in a status file.
 * Returns 0 when the field is absent, 1 for a single namespace level. */
size_t nx_io_nspid_depth(const char *status_text);

/* Scan a directory for a file name prefix. */
bool nx_io_dir_has_prefix(const char *root, const char *path, const char *prefix);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_COMMON_IO_H */
