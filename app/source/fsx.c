// SPDX-License-Identifier: AGPL-3.0-or-later
#include "fsx.h"

#include "updater/upd_crypto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#define make_dir(p) mkdir(p, 0777)
#endif

void (*fsx_step)(void);

static void step(void) {
    if (fsx_step) fsx_step();
}

int fsx_kind(const char *path) {
    struct stat s;
    if (stat(path, &s)) return 0;
    return S_ISDIR(s.st_mode) ? 2 : 1;
}

char *fsx_read(const char *path, size_t max, size_t *n) {
    if (fsx_kind(path) != 1) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *out = NULL;
    size_t got = 0;
    if (!fseek(f, 0, SEEK_END)) {
        const long size = ftell(f);
        if (size >= 0 && (size_t)size <= max && !fseek(f, 0, SEEK_SET) && (out = malloc((size_t)size + 1))) {
            got = fread(out, 1, (size_t)size, f);
            if (got != (size_t)size) {
                free(out);
                out = NULL;
            }
        }
    }
    fclose(f);
    if (!out) return NULL;
    out[got] = 0;
    if (n) *n = got;
    return out;
}

// In the tests the power can also go when half of a file is written.
static void tear(const char *path, const void *data, size_t n) {
    if (!fsx_step) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(data, 1, n / 2, f);
    fclose(f);
    step();
}

int fsx_write(const char *path, const void *data, size_t n) {
    step();
    tear(path, data, n);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n;
    if (fclose(f)) ok = 0;
    if (!ok) return 0;
    UpdSha256 s;
    uint8_t digest[32];
    char want[65], got[65];
    upd_sha256_init(&s);
    upd_sha256_update(&s, data, n);
    upd_sha256_final(&s, digest);
    upd_hex(digest, 32, want);
    return fsx_hash(path, got) && !strcmp(want, got);
}

int fsx_hash(const char *path, char hex[65]) {
    hex[0] = 0;
    if (fsx_kind(path) != 1) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t *block = malloc(64 * 1024), digest[32];
    UpdSha256 s;
    upd_sha256_init(&s);
    size_t n;
    while (block && (n = fread(block, 1, 64 * 1024, f)) > 0) upd_sha256_update(&s, block, n);
    const int ok = block && !ferror(f);
    fclose(f);
    free(block);
    if (!ok) return 0;
    upd_sha256_final(&s, digest);
    upd_hex(digest, 32, hex);
    return 1;
}

int fsx_copy(const char *from, const char *to, const char *hash) {
    step();
    tear(to, "half a copy", 11);
    FILE *in = fopen(from, "rb");
    if (!in) return 0;
    FILE *out = fopen(to, "wb");
    char *block = malloc(64 * 1024), got[65];
    int ok = out && block;
    size_t n;
    while (ok && (n = fread(block, 1, 64 * 1024, in)) > 0) ok = fwrite(block, 1, n, out) == n;
    if (ferror(in)) ok = 0;
    fclose(in);
    if (out && fclose(out)) ok = 0;
    free(block);
    return ok && fsx_hash(to, got) && !strcmp(got, hash);
}

int fsx_move(const char *from, const char *to) {
    if (fsx_kind(to)) return 0;
    step();
    return !rename(from, to);
}

int fsx_remove(const char *path) {
    if (!fsx_kind(path)) return 1;
    step();
    return !remove(path) || !fsx_kind(path);
}

int fsx_mkdirs(const char *path) {
    char part[FSX_PATH];
    if (strlen(path) >= sizeof part) return 0;
    strcpy(part, path);
    const char *colon = strchr(part, ':');
    for (char *p = part + (colon ? colon - part + 2 : 1); *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (!fsx_kind(part)) {
            step();
            if (make_dir(part) && fsx_kind(part) != 2) return 0;
        } else if (fsx_kind(part) != 2) {
            return 0;
        }
        *p = '/';
    }
    return 1;
}

int fsx_rmdir(const char *path) {
    if (fsx_kind(path) != 2) return 0;
    step();
    return !rmdir(path);
}

static int beside(const char *path, char out[FSX_PATH]) {
    return (size_t)snprintf(out, FSX_PATH, "%s.new", path) < FSX_PATH;
}

// The last line says that the text is whole. The formats kept this way take a line with # as a comment.
#define END "#end\n"

static char *read_whole(const char *path, size_t max) {
    size_t n;
    char *text = fsx_read(path, max, &n);
    if (text && n >= sizeof END - 1 && !strcmp(text + n - (sizeof END - 1), END)) {
        text[n - (sizeof END - 1)] = 0;
        return text;
    }
    free(text);
    return NULL;
}

int fsx_state_write(const char *path, const char *text) {
    char fresh[FSX_PATH], *whole = malloc(strlen(text) + sizeof END);
    int ok = whole && beside(path, fresh) && fsx_mkdirs(path);
    // Without the main file, <path>.new may be the only good copy: put it in its place before writing over it.
    if (ok && !fsx_kind(path)) {
        char *kept = read_whole(fresh, 1 << 20);
        if (kept) ok = fsx_move(fresh, path);
        free(kept);
    }
    if (ok) {
        strcpy(whole, text);
        strcat(whole, END);
        ok = fsx_write(fresh, whole, strlen(whole)) && fsx_remove(path) && fsx_move(fresh, path);
    }
    free(whole);
    return ok;
}

char *fsx_state_read(const char *path, size_t max) {
    char fresh[FSX_PATH];
    if (fsx_kind(path)) return read_whole(path, max);
    // Half a file is one that was never finished: nothing had been done yet when the power went.
    return beside(path, fresh) ? read_whole(fresh, max) : NULL;
}

int fsx_state_remove(const char *path) {
    char fresh[FSX_PATH];
    // The new copy goes first, or a power cut in between would bring it back.
    return beside(path, fresh) && fsx_remove(fresh) && fsx_remove(path);
}
