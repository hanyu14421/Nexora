#define _POSIX_C_SOURCE 200809L

#include "nexora/common/io.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#ifdef __linux__
#include <linux/limits.h>
#endif
#include <unistd.h>

static bool nx_join(const char *root, const char *path, char *out, size_t cap)
{
    size_t blen;
    size_t plen;
    bool need_sep;
    size_t i = 0;

    if (out == NULL || cap == 0 || path == NULL) {
        return false;
    }
    const char *base = (root != NULL) ? root : "";
    blen = strlen(base);
    while (blen > 0 && base[blen - 1] == '/') {
        blen--;
    }
    plen = strlen(path);
    need_sep = (blen > 0 && path[0] != '/');
    if (blen + (need_sep ? 1u : 0u) + plen + 1u > cap) {
        return false;
    }
    if (blen > 0) {
        memcpy(out, base, blen);
        i = blen;
    }
    if (need_sep) {
        out[i++] = '/';
    }
    memcpy(out + i, path, plen + 1u);
    return true;
}

static nx_error nx_errno_to_error(int code)
{
    switch (code) {
    case ENOENT:
    case ENOTDIR:
        return NX_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
        return NX_ERR_PERMISSION;
    case ENAMETOOLONG:
        return NX_ERR_OVERFLOW;
    default:
        return NX_ERR_IO;
    }
}

nx_error nx_io_read_file_ex(const char *root, const char *path, char *buf, size_t cap,
                            size_t *out_len, bool *truncated)
{
    char full[NX_PATH_MAX];
    size_t total = 0;
    int fd;

    if (truncated != NULL) {
        *truncated = false;
    }
    if (buf == NULL || cap < 2 || path == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!nx_join(root, path, full, sizeof(full))) {
        return NX_ERR_OVERFLOW;
    }
    fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return nx_errno_to_error(errno);
    }
    while (total + 1u < cap) {
        ssize_t n = read(fd, buf + total, cap - 1u - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved = errno;
            (void)close(fd);
            return nx_errno_to_error(saved);
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    if (total + 1u == cap) {
        char probe;
        while (true) {
            ssize_t n = read(fd, &probe, 1);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n > 0 && truncated != NULL) {
                *truncated = true;
            } else if (n < 0) {
                int saved = errno;
                (void)close(fd);
                return nx_errno_to_error(saved);
            }
            break;
        }
    }
    buf[total] = '\0';
    (void)close(fd);
    if (out_len != NULL) {
        *out_len = total;
    }
    return NX_OK;
}

nx_error nx_io_read_file(const char *root, const char *path, char *buf, size_t cap,
                         size_t *out_len)
{
    bool truncated = false;
    nx_error err = nx_io_read_file_ex(root, path, buf, cap, out_len, &truncated);

    if (err == NX_OK && truncated) {
        return NX_ERR_OVERFLOW;
    }
    return err;
}

nx_error nx_io_read_first_line(const char *root, const char *path, char *buf, size_t cap)
{
    char raw[NX_VALUE_MAX * 2];
    size_t len = 0;
    size_t i = 0;
    nx_error err;

    if (buf == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    err = nx_io_read_file(root, path, raw, sizeof(raw), &len);
    if (err != NX_OK) {
        return err;
    }
    while (i < len && raw[i] != '\n' && raw[i] != '\0' && i + 1u < cap) {
        buf[i] = raw[i];
        i++;
    }
    buf[i] = '\0';
    while (i > 0 && isspace((unsigned char)buf[i - 1])) {
        buf[--i] = '\0';
    }
    if (i > 0) {
        size_t start = 0;
        while (buf[start] == ' ' || buf[start] == '\t') {
            start++;
        }
        if (start > 0) {
            memmove(buf, buf + start, i - start + 1u);
        }
    }
    return NX_OK;
}

nx_error nx_io_read_link(const char *root, const char *path, char *buf, size_t cap)
{
    char full[NX_PATH_MAX];
    ssize_t n;

    if (buf == NULL || cap < 2 || path == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!nx_join(root, path, full, sizeof(full))) {
        return NX_ERR_OVERFLOW;
    }
    n = readlink(full, buf, cap - 1u);
    if (n < 0 && errno == EINVAL) {
        /* Synthetic roots (test fixtures) may materialize a namespace link as
         * a regular file whose content is the link target. A real /proc entry
         * is always a symlink, so this fallback never changes live detection;
         * it only keeps fixture trees representable as plain files. */
        int fd = open(full, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return nx_errno_to_error(errno);
        }
        n = read(fd, buf, cap - 1u);
        (void)close(fd);
        if (n <= 0) {
            return n == 0 ? NX_ERR_NOT_FOUND : NX_ERR_IO;
        }
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
            n--;
        }
    } else if (n < 0) {
        return nx_errno_to_error(errno);
    }
    /* readlink() and the fixture-file fallback cannot distinguish "exactly
     * cap - 1 bytes" from "truncated". Treat that boundary as overflow so a
     * long namespace target is never silently compared as a prefix. */
    if (n >= (ssize_t)cap - 1) {
        return NX_ERR_OVERFLOW;
    }
    buf[n] = '\0';
    return NX_OK;
}

bool nx_io_exists(const char *root, const char *path)
{
    return nx_io_probe_exists(root, path) == NX_STATUS_DETECTED;
}

nx_status nx_io_probe_exists(const char *root, const char *path)
{
    char full[NX_PATH_MAX];

    if (path == NULL || !nx_join(root, path, full, sizeof(full))) {
        return NX_STATUS_ERROR;
    }
    if (access(full, F_OK) == 0) {
        return NX_STATUS_DETECTED;
    }
    switch (errno) {
    case ENOENT:
    case ENOTDIR:
        return NX_STATUS_NOT_DETECTED;
    case EACCES:
    case EPERM:
        return NX_STATUS_INACCESSIBLE;
    default:
        return NX_STATUS_ERROR;
    }
}

nx_error nx_io_lookup_environ(const char *root, const char *path, const char *key, char *buf,
                              size_t cap)
{
    char block[8192];
    size_t len = 0;
    size_t pos = 0;
    size_t keylen;
    nx_error err;

    if (buf == NULL || cap == 0 || key == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    err = nx_io_read_file(root, path, block, sizeof(block), &len);
    if (err != NX_OK) {
        return err;
    }
    keylen = strlen(key);
    while (pos < len) {
        size_t end = pos;
        while (end < len && block[end] != '\0') {
            end++;
        }
        if (end > pos && end - pos > keylen && block[pos + keylen] == '=' &&
            strncmp(block + pos, key, keylen) == 0) {
            size_t vlen = end - pos - keylen - 1u;
            if (vlen == 0) {
                return NX_ERR_NOT_FOUND;
            }
            if (vlen >= cap) {
                return NX_ERR_OVERFLOW;
            }
            memcpy(buf, block + pos + keylen + 1u, vlen);
            buf[vlen] = '\0';
            return NX_OK;
        }
        pos = end + 1u;
    }
    return NX_ERR_NOT_FOUND;
}

static void nx_trim(char *s)
{
    size_t len = strlen(s);
    size_t start = 0;

    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    while (s[start] != '\0' && isspace((unsigned char)s[start])) {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1u);
    }
}

nx_error nx_io_lookup_keyvalue(const char *text, const char *key, char *buf, size_t cap)
{
    size_t i = 0;
    size_t keylen;

    if (text == NULL || key == NULL || buf == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    keylen = strlen(key);
    while (text[i] != '\0') {
        size_t line_start = i;
        size_t line_end = i;
        char line[NX_VALUE_MAX];
        size_t len;

        while (text[line_end] != '\0' && text[line_end] != '\n') {
            line_end++;
        }
        len = line_end - line_start;
        if (len >= sizeof(line)) {
            len = sizeof(line) - 1u;
        }
        memcpy(line, text + line_start, len);
        line[len] = '\0';
        nx_trim(line);
        if (line[0] != '#' && strncmp(line, key, keylen) == 0 && line[keylen] == '=') {
            const char *value = line + keylen + 1u;
            size_t vlen;
            if (value[0] == '"' || value[0] == '\'') {
                char quote = value[0];
                value++;
                vlen = strlen(value);
                if (vlen > 0 && value[vlen - 1] == quote) {
                    vlen--;
                }
            } else {
                vlen = strlen(value);
            }
            if (vlen == 0) {
                return NX_ERR_NOT_FOUND;
            }
            if (vlen >= cap) {
                return NX_ERR_OVERFLOW;
            }
            memcpy(buf, value, vlen);
            buf[vlen] = '\0';
            return NX_OK;
        }
        i = (text[line_end] == '\n') ? line_end + 1u : line_end;
        if (text[line_end] == '\0') {
            break;
        }
    }
    return NX_ERR_NOT_FOUND;
}

nx_error nx_io_lookup_status_field(const char *text, const char *field, char *buf, size_t cap)
{
    size_t flen;
    size_t i = 0;

    if (text == NULL || field == NULL || buf == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    flen = strlen(field);
    while (text[i] != '\0') {
        size_t line_start = i;
        size_t line_end = i;

        while (text[line_end] != '\0' && text[line_end] != '\n') {
            line_end++;
        }
        if (line_end - line_start > flen && strncmp(text + line_start, field, flen) == 0 &&
            text[line_start + flen] == ':') {
            size_t vstart = line_start + flen + 1u;
            size_t vlen = line_end - vstart;
            while (vlen > 0 && isspace((unsigned char)text[vstart])) {
                vstart++;
                vlen--;
            }
            while (vlen > 0 && isspace((unsigned char)text[vstart + vlen - 1])) {
                vlen--;
            }
            if (vlen == 0) {
                return NX_ERR_NOT_FOUND;
            }
            if (vlen >= cap) {
                return NX_ERR_OVERFLOW;
            }
            memcpy(buf, text + vstart, vlen);
            buf[vlen] = '\0';
            return NX_OK;
        }
        i = (text[line_end] == '\n') ? line_end + 1u : line_end;
        if (text[line_end] == '\0') {
            break;
        }
    }
    return NX_ERR_NOT_FOUND;
}

size_t nx_io_nspid_depth(const char *status_text)
{
    size_t i = 0;
    const char *tag = "NSpid:";

    if (status_text == NULL) {
        return 0;
    }
    while (status_text[i] != '\0') {
        size_t line_start = i;
        size_t line_end = i;
        size_t count = 0;
        bool in_token = false;

        while (status_text[line_end] != '\0' && status_text[line_end] != '\n') {
            line_end++;
        }
        if (line_end - line_start >= 6 && strncmp(status_text + line_start, tag, 6) == 0) {
            size_t p = line_start + 6u;
            while (p < line_end) {
                if (isspace((unsigned char)status_text[p])) {
                    in_token = false;
                } else if (!in_token) {
                    in_token = true;
                    count++;
                }
                p++;
            }
            return count;
        }
        i = (status_text[line_end] == '\n') ? line_end + 1u : line_end;
        if (status_text[line_end] == '\0') {
            break;
        }
    }
    return 0;
}

bool nx_io_dir_has_prefix(const char *root, const char *path, const char *prefix)
{
    char full[NX_PATH_MAX];
    DIR *dir;
    struct dirent *entry;
    bool found = false;

    if (path == NULL || prefix == NULL || !nx_join(root, path, full, sizeof(full))) {
        return false;
    }
    dir = opendir(full);
    if (dir == NULL) {
        return false;
    }
    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, prefix, strlen(prefix)) == 0) {
            found = true;
            break;
        }
    }
    (void)closedir(dir);
    return found;
}
