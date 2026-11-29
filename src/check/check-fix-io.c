#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "check-fix-internal.h"
#include "nexora/check/fix.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NX_FIX_MAX_BYTES (4u * 1024u * 1024u)
#define NX_FIX_PATH_MAX 4096

static void set_error(nx_fix_summary *summary, const char *path, const char *message)
{
    summary->errors++;
    /* The path can be longer than the diagnostic buffer; keep the stable
     * message and truncate only the path prefix instead of the reason. */
    (void)snprintf(summary->error, sizeof(summary->error), "%.180s: %.32s", path, message);
}

static int unit_kind(const char *name)
{
    size_t n = strlen(name);

    if (n > 8 && strcmp(name + n - 8, ".service") == 0) {
        return 1;
    }
    if (n > 7 && strcmp(name + n - 7, ".socket") == 0) {
        return 2;
    }
    if (n > 6 && strcmp(name + n - 6, ".timer") == 0) {
        return 3;
    }
    return 0;
}

static nx_error read_all(const char *path, char **out, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    char *buf;
    struct stat st;
    size_t n;

    if (fp == NULL) {
        return NX_ERR_IO;
    }
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(fp);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if ((uintmax_t)st.st_size > NX_FIX_MAX_BYTES) {
        fclose(fp);
        return NX_ERR_OVERFLOW;
    }
    buf = malloc((size_t)st.st_size + 1u);
    if (buf == NULL) {
        fclose(fp);
        return NX_ERR_INTERNAL;
    }
    n = fread(buf, 1, (size_t)st.st_size, fp);
    if (n != (size_t)st.st_size || ferror(fp)) {
        free(buf);
        fclose(fp);
        return NX_ERR_IO;
    }
    buf[n] = '\0';
    fclose(fp);
    *out = buf;
    *out_len = n;
    return NX_OK;
}

static nx_fix_fsync_hook fsync_hook;

void nx_fix_set_fsync_hook(nx_fix_fsync_hook hook)
{
    fsync_hook = hook;
}

/* Make the rename durable across a crash, not merely atomically visible. */
static int sync_parent_dir(const char *resolved)
{
    char parent[NX_FIX_PATH_MAX];
    const char *slash = strrchr(resolved, '/');
    int dfd;
    int rc;

    if (slash == NULL) {
        (void)snprintf(parent, sizeof(parent), ".");
    } else if (slash == resolved) {
        (void)snprintf(parent, sizeof(parent), "/");
    } else {
        size_t n = (size_t)(slash - resolved);
        if (n >= sizeof(parent)) {
            return -1;
        }
        memcpy(parent, resolved, n);
        parent[n] = '\0';
    }
    dfd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        return errno;
    }
    rc = fsync(dfd);
    {
        int saved = errno;
        (void)close(dfd);
        errno = saved;
    }
    return rc == 0 ? 0 : (errno != 0 ? errno : EIO);
}

static nx_error write_all(const char *path, const char *text, size_t len)
{
    struct stat st;
    char resolved[NX_FIX_PATH_MAX];
    char tmp[NX_FIX_PATH_MAX + 16];
    int fd;
    size_t done = 0;

    if (realpath(path, resolved) == NULL || stat(resolved, &st) != 0) {
        return NX_ERR_IO;
    }
    if (snprintf(tmp, sizeof(tmp), "%s.tmp.XXXXXX", resolved) >= (int)sizeof(tmp)) {
        return NX_ERR_OVERFLOW;
    }
    fd = mkstemp(tmp);
    if (fd < 0) {
        return NX_ERR_IO;
    }
    if (fchmod(fd, st.st_mode & 07777u) != 0) {
        close(fd);
        (void)unlink(tmp);
        return NX_ERR_IO;
    }
    while (done < len) {
        ssize_t w = write(fd, text + done, len - done);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            (void)unlink(tmp);
            return NX_ERR_IO;
        }
        if (w == 0) {
            (void)close(fd);
            (void)unlink(tmp);
            return NX_ERR_IO;
        }
        done += (size_t)w;
    }
    {
        int sync_rc = fsync_hook != NULL ? fsync_hook(fd) : fsync(fd);
        int close_rc = close(fd);

        if (sync_rc != 0 || close_rc != 0) {
            (void)unlink(tmp);
            return NX_ERR_IO;
        }
    }
    if (rename(tmp, resolved) != 0) {
        (void)unlink(tmp);
        return NX_ERR_IO;
    }
    if (sync_parent_dir(resolved) != 0) {
        return NX_ERR_IO;
    }
    return NX_OK;
}

static nx_error fix_file(const char *path, nx_fix_summary *summary, FILE *log)
{
    char *src = NULL;
    char *norm = NULL;
    char *dst = NULL;
    size_t dst_cap;
    size_t len = 0;
    size_t pos = 0;
    size_t npos = 0;
    size_t out_pos = 0;
    size_t line = 1;
    bool had_cr = false;
    const nx_section_spec *current = NULL;
    nx_error err;
    size_t changes_before;

    if (unit_kind(path) == 0) {
        summary->skipped++;
        return NX_OK;
    }
    summary->files++;
    changes_before = summary->changes;
    err = read_all(path, &src, &len);
    if (err != NX_OK) {
        set_error(summary, path, "cannot read unit file");
        return err;
    }
    if (memchr(src, '\0', len) != NULL) {
        free(src);
        set_error(summary, path, "NUL byte in unit file");
        return NX_ERR_PARSE;
    }
    norm = malloc(len + 1u);
    dst_cap = len * 2u + 64u;
    if (dst_cap < 64u) {
        dst_cap = 64u;
    }
    dst = malloc(dst_cap);
    if (norm == NULL || dst == NULL) {
        free(src);
        free(norm);
        free(dst);
        set_error(summary, path, "out of memory");
        return NX_ERR_INTERNAL;
    }

    if (len >= 3u && (unsigned char)src[0] == 0xef && (unsigned char)src[1] == 0xbb &&
        (unsigned char)src[2] == 0xbf) {
        pos = 3u;
        summary->changes++;
        if (log != NULL) {
            (void)fprintf(log, "fixed %s:0: removed UTF-8 BOM\n", path);
        }
    }
    while (pos < len) {
        if (src[pos] == '\r' && pos + 1u < len && src[pos + 1u] == '\n') {
            had_cr = true;
            norm[npos++] = '\n';
            pos += 2u;
        } else {
            /* A bare CR is not a line ending and must stay byte-for-byte;
             * the parser will reject it after the repair pass. */
            norm[npos++] = src[pos++];
        }
    }
    norm[npos] = '\0';
    if (had_cr) {
        summary->changes++;
        if (log != NULL) {
            (void)fprintf(log, "fixed %s:0: normalized CRLF to LF\n", path);
        }
    }

    pos = 0;
    while (pos < npos) {
        char *nl = strchr(norm + pos, '\n');
        char *line_start = norm + pos;
        size_t line_len;
        char *out_line;
        char reason[NX_FIX_REASON_MAX];
        bool changed;

        if (nl != NULL) {
            *nl = '\0';
            line_len = (size_t)(nl - line_start);
            pos = (size_t)(nl - norm) + 1u;
        } else {
            line_len = strlen(line_start);
            pos = npos;
        }
        out_line = malloc(line_len + 32u);
        if (out_line == NULL) {
            free(src);
            free(norm);
            free(dst);
            set_error(summary, path, "out of memory");
            return NX_ERR_INTERNAL;
        }
        changed = nx_fix_line(line_start, &current, out_line, line_len + 32u, reason,
                              sizeof(reason));
        if (!changed || strcmp(out_line, line_start) == 0) {
            (void)snprintf(out_line, line_len + 32u, "%s", line_start);
        } else {
            summary->changes++;
            if (log != NULL) {
                (void)fprintf(log, "fixed %s:%zu: %s\n", path, line, reason);
            }
        }
        {
            size_t out_len = strlen(out_line);
            if (out_pos + out_len + (nl != NULL ? 1u : 0u) >= dst_cap) {
                free(out_line);
                free(src);
                free(norm);
                free(dst);
                set_error(summary, path, "repaired file grew unexpectedly");
                return NX_ERR_OVERFLOW;
            }
            memcpy(dst + out_pos, out_line, out_len);
            out_pos += out_len;
            if (nl != NULL) {
                dst[out_pos++] = '\n';
            }
        }
        free(out_line);
        line++;
    }
    dst[out_pos] = '\0';

    if (summary->changes == changes_before) {
        free(src);
        free(norm);
        free(dst);
        return NX_OK;
    }
    err = write_all(path, dst, out_pos);
    if (err != NX_OK) {
        set_error(summary, path, "cannot rewrite unit file");
    } else {
        summary->changed_files++;
    }
    free(src);
    free(norm);
    free(dst);
    return err;
}

static nx_error fix_dir(const char *dir, nx_fix_summary *summary, FILE *log)
{
    DIR *d = opendir(dir);
    struct dirent *ent;

    if (d == NULL) {
        set_error(summary, dir, "cannot open unit directory");
        return NX_ERR_IO;
    }
    while ((ent = readdir(d)) != NULL) {
        char path[NX_FIX_PATH_MAX];

        if (unit_kind(ent->d_name) == 0) {
            continue;
        }
        if (snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name) >= (int)sizeof(path)) {
            {
                char joined[NX_FIX_PATH_MAX];
                (void)snprintf(joined, sizeof(joined), "%s/%s", dir, ent->d_name);
                set_error(summary, joined, "path too long");
            }
            continue;
        }
        (void)fix_file(path, summary, log);
    }
    closedir(d);
    return NX_OK;
}

nx_error nx_check_fix_path(const char *path, nx_fix_summary *summary, FILE *log)
{
    struct stat st;

    if (path == NULL || summary == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (stat(path, &st) != 0) {
        set_error(summary, path, "path does not exist");
        return NX_ERR_NOT_FOUND;
    }
    if (S_ISDIR(st.st_mode)) {
        return fix_dir(path, summary, log);
    }
    return fix_file(path, summary, log);
}
