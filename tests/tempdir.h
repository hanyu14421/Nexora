/* Small temp-directory helper shared by service manager tests. */
#ifndef NEXORA_TESTS_TEMPDIR_H
#define NEXORA_TESTS_TEMPDIR_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int nx_tmp_make(char *out, size_t cap, const char *tag)
{
    int n = snprintf(out, cap, "/tmp/nx-%s-XXXXXX", tag);

    if (n < 0 || (size_t)n >= cap) {
        return 0;
    }
    return mkdtemp(out) != NULL;
}

static int nx_tmp_write(const char *dir, const char *name, const char *text)
{
    char path[512];
    FILE *f;
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);

    if (n < 0 || (size_t)n >= sizeof(path)) {
        return 0;
    }
    f = fopen(path, "w");
    if (f == NULL) {
        return 0;
    }
    if (fputs(text, f) == EOF) {
        fclose(f);
        return 0;
    }
    return fclose(f) == 0;
}

#endif /* NEXORA_TESTS_TEMPDIR_H */
