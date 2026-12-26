// SPDX-License-Identifier: AGPL-3.0-or-later
#include "install.h"

#include "fsx.h"
#include "updater/upd_crypto.h"
#include "updater/upd_zip.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define HOME "config/infinity/"
#define CONTENTS "atmosphere/contents/"
#define LOGIN "romfs/infinity/login.txt"
#define SERVER "romfs/infinity/server.txt"
enum { RECORD_MAX = 128 * 1024 };

static char g_root[256] = "sdmc:";

void inst_set_root(const char *root) { snprintf(g_root, sizeof g_root, "%s", root); }

int inst_path(char out[], size_t cap, const char *rel) { return (size_t)snprintf(out, cap, "%s/%s", g_root, rel) < cap; }

int inst_title_ok(const char *title) {
    if (strlen(title) != 16) return 0;
    for (const char *p = title; *p; p++)
        if (!isxdigit((unsigned char)*p)) return 0;
    return 1;
}

static int full(char out[FSX_PATH], const char *rel) { return inst_path(out, FSX_PATH, rel); }

static void say(char *why, size_t cap, const char *text) {
    if (why && cap) snprintf(why, cap, "%s", text);
}

static const InstFile *find(const InstFile *list, int n, const char *path) {
    for (int i = 0; i < n; i++)
        if (!strcasecmp(list[i].path, path)) return &list[i];   // the card doesn't tell the two cases apart
    return NULL;
}

static int is_ours(const InstRecord *r, const char *path, const char *hash) {
    for (int i = 0; i < r->nfiles; i++)
        if (!strcasecmp(r->files[i].path, path) && !strcmp(r->files[i].hash, hash)) return 1;
    for (int i = 0; i < r->nolds; i++)
        if (!strcasecmp(r->olds[i].path, path) && !strcmp(r->olds[i].hash, hash)) return 1;
    return 0;
}

static void copy_file(InstFile *to, const char *path, const char *hash) {
    snprintf(to->path, sizeof to->path, "%s", path);
    snprintf(to->hash, sizeof to->hash, "%s", hash);
}

// ---- the record
static int record_path(char out[FSX_PATH], const char *title) {
    char rel[80];
    snprintf(rel, sizeof rel, HOME "installed/%s.txt", title);
    return full(out, rel);
}

static int record_write(const InstRecord *r) {
    char path[FSX_PATH], *text = malloc(RECORD_MAX);
    if (!text || !record_path(path, r->patch.title)) {
        free(text);
        return 0;
    }
    const Patch *p = &r->patch;
    size_t n = (size_t)snprintf(text, RECORD_MAX, "v=1\nstate=%s\ntitle=%s\nname=%s\nversion=%s\npackage=%s\nsigner=%s\nlink=%s\napp=%s\n",
                                r->state, p->title, p->name, p->version, p->hash, p->signer, r->link, p->app);
    // At most 3 * 48 lines of 230 characters and 64 of 170: far below RECORD_MAX.
    if (p->login) n += (size_t)snprintf(text + n, RECORD_MAX - n, "login=1\n");
    if (p->servers[0]) n += (size_t)snprintf(text + n, RECORD_MAX - n, "servers=%s\n", p->servers);
    for (int i = 0; i < p->nversions; i++) n += (size_t)snprintf(text + n, RECORD_MAX - n, "for=%s\n", p->versions[i]);
    for (int i = 0; i < r->ndirs; i++) n += (size_t)snprintf(text + n, RECORD_MAX - n, "dir=%s\n", r->dirs[i]);
    for (int i = 0; i < r->nfiles; i++)
        n += (size_t)snprintf(text + n, RECORD_MAX - n, "file=%s %s\n", r->files[i].hash, r->files[i].path);
    for (int i = 0; i < r->nolds; i++)
        n += (size_t)snprintf(text + n, RECORD_MAX - n, "old=%s %s\n", r->olds[i].hash, r->olds[i].path);
    for (int i = 0; i < r->nbackups; i++)
        n += (size_t)snprintf(text + n, RECORD_MAX - n, "backup=%s %s\n", r->backups[i].hash, r->backups[i].path);
    const int ok = fsx_state_write(path, text);
    free(text);
    return ok;
}

static int read_file_line(const char *value, InstFile *list, int *n) {
    if (*n >= INST_FILES || strlen(value) < 66 || value[64] != ' ') return 0;
    InstFile *f = &list[*n];
    memcpy(f->hash, value, 64);
    f->hash[64] = 0;
    if (strlen(value + 65) >= sizeof f->path || !upd_zip_name_ok(value + 65)) return 0;
    strcpy(f->path, value + 65);
    ++*n;
    return 1;
}

int inst_load(const char *title, InstRecord *r) {
    char path[FSX_PATH];
    memset(r, 0, sizeof *r);
    if (!inst_title_ok(title) || !record_path(path, title)) return -1;
    char *text = fsx_state_read(path, RECORD_MAX);
    if (!text) {
        return fsx_kind(path) ? -1 : 0;
    }
    Patch *p = &r->patch;
    int ok = !strncmp(text, "v=1\n", 4);
    for (char *line = strtok(text, "\n"); line && ok; line = strtok(NULL, "\n")) {
        char *value = strchr(line, '=');
        if (!value) {
            ok = 0;
            break;
        }
        *value++ = 0;
        const struct { const char *key; char *out; size_t cap; } texts[] = {
            {"state", r->state, sizeof r->state},      {"title", p->title, sizeof p->title},
            {"name", p->name, sizeof p->name},         {"version", p->version, sizeof p->version},
            {"package", p->hash, sizeof p->hash},      {"signer", p->signer, sizeof p->signer},
            {"link", r->link, sizeof r->link},         {"app", p->app, sizeof p->app},
            {"servers", p->servers, sizeof p->servers},
            {"game", p->name, sizeof p->name},   // the test builds before links
        };
        for (size_t i = 0; i < sizeof texts / sizeof *texts; i++)
            if (!strcmp(line, texts[i].key)) ok = (size_t)snprintf(texts[i].out, texts[i].cap, "%s", value) < texts[i].cap;
        if (!strcmp(line, "login")) p->login = !strcmp(value, "1");
        if (!strcmp(line, "for")) {
            ok = p->nversions < PATCH_VERSIONS && strlen(value) < sizeof p->versions[0];
            if (ok) strcpy(p->versions[p->nversions++], value);
        }
        if (!strcmp(line, "file")) ok = read_file_line(value, r->files, &r->nfiles);
        if (!strcmp(line, "old")) ok = read_file_line(value, r->olds, &r->nolds);
        if (!strcmp(line, "backup")) ok = read_file_line(value, r->backups, &r->nbackups);
        if (!strcmp(line, "dir")) {
            ok = r->ndirs < INST_DIRS && strlen(value) < INST_NAME && upd_zip_name_ok(value);
            if (ok) strcpy(r->dirs[r->ndirs++], value);
        }
    }
    free(text);
    ok = ok && !strcasecmp(p->title, title) &&
         (!strcmp(r->state, "installing") || !strcmp(r->state, "installed") || !strcmp(r->state, "removing"));
    return ok ? 1 : -1;
}

int inst_intact(const InstRecord *r) {
    char path[FSX_PATH], hash[65];
    for (int i = 0; i < r->nfiles; i++)
        if (!full(path, r->files[i].path) || !fsx_hash(path, hash) || strcmp(hash, r->files[i].hash)) return 0;
    return 1;
}

// ---- the player's own files
// Named after their content, so two different files never share a place.
static int backup_path(char out[FSX_PATH], const char *title, const InstFile *f) {
    char rel[INST_NAME + 80];
    const char *base = strrchr(f->path, '/');
    snprintf(rel, sizeof rel, HOME "backup/%s/%.16s-%s", title, f->hash, base ? base + 1 : f->path);
    return full(out, rel);
}

static int scratch_path(char out[FSX_PATH]) { return full(out, HOME "tmp/file"); }

// Puts a file in its place: a copy beside it first, checked, then a rename.
static int put_back(const char *title, const InstFile *f) {
    char from[FSX_PATH], tmp[FSX_PATH], to[FSX_PATH];
    return backup_path(from, title, f) && scratch_path(tmp) && full(to, f->path) && fsx_mkdirs(tmp) && fsx_mkdirs(to) &&
           fsx_copy(from, tmp, f->hash) && fsx_move(tmp, to);
}

// The two files that the app itself leaves for a patch: LOGIN and SERVER.
static int own_path(char out[FSX_PATH], const char *title, const char *which) {
    char rel[INST_NAME];
    snprintf(rel, sizeof rel, CONTENTS "%s/%s", title, which);
    return full(out, rel);
}

static int login_path(char out[FSX_PATH], const char *title) { return own_path(out, title, LOGIN); }

// Everything of r off the card. Safe to run again after a power cut at any point.
static InstResult take_out(InstRecord *r, int *kept, char *why, size_t cap) {
    char path[FSX_PATH], hash[65], tmp[FSX_PATH];
    int left = 0, failed = 0;
    strcpy(r->state, "removing");
    if (!record_write(r)) {
        say(why, cap, "The SD card can't be written.");
        return INST_DISK;
    }
    if (!login_path(path, r->patch.title) || !fsx_remove(path)) failed = 1;
    if (!own_path(path, r->patch.title, SERVER) || !fsx_remove(path)) failed = 1;
    for (int k = 0; k < 2; k++) {
        const InstFile *list = k ? r->olds : r->files;
        for (int i = 0; i < (k ? r->nolds : r->nfiles); i++) {
            const char *rel = list[i].path;
            if (k && find(r->files, r->nfiles, rel)) continue;   // seen already
            const InstFile *mine = find(r->backups, r->nbackups, rel);
            if (!full(path, rel) || fsx_kind(path) != 1) continue;
            if (!fsx_hash(path, hash)) {
                failed = 1;
            } else if (mine && !strcmp(hash, mine->hash)) {
                continue;   // the player's own, never replaced or already back
            } else if (is_ours(r, rel, hash)) {
                if (!fsx_remove(path)) failed = 1;
            } else {
                left++;
            }
        }
    }
    for (int i = 0; i < r->nbackups && !failed; i++) {
        const InstFile *b = &r->backups[i];
        char saved[FSX_PATH];
        if (!full(path, b->path) || !backup_path(saved, r->patch.title, b)) continue;
        if (!fsx_kind(path) && !put_back(r->patch.title, b)) failed = 1;
        // The copy goes only once the player's file is in its place. A file they changed since keeps it.
        if (!failed && fsx_hash(path, hash) && !strcmp(hash, b->hash) && !fsx_remove(saved)) failed = 1;
    }
    if (failed) {
        say(why, cap, "The SD card refused a change. Open the app again to finish.");
        return INST_DISK;   // the record stays, so the next start goes on from here
    }
    for (int i = r->ndirs - 1; i >= 0; i--)
        if (full(path, r->dirs[i])) fsx_rmdir(path);   // stays when the player has something in it
    if (scratch_path(tmp)) fsx_remove(tmp);
    char rel[80];
    snprintf(rel, sizeof rel, HOME "backup/%s", r->patch.title);
    if (full(path, rel)) fsx_rmdir(path);
    if (kept) *kept = left;
    if (!record_path(path, r->patch.title) || !fsx_state_remove(path)) {
        say(why, cap, "The SD card refused a change. Open the app again to finish.");
        return INST_DISK;
    }
    return INST_OK;
}

InstResult inst_remove(const char *title, int *kept, char *why, size_t cap) {
    InstRecord *r = malloc(sizeof *r);
    InstResult result = INST_DISK;
    if (kept) *kept = 0;
    const int have = r ? inst_load(title, r) : -1;
    if (have < 0) say(why, cap, "The app's record of this game can't be read.");
    if (have == 0) result = INST_OK;
    if (have > 0) result = take_out(r, kept, why, cap);
    free(r);
    return result;
}

// The games there is a record of, -1 on failure. First the names, because the folder changes while they are worked on.
static int recorded(char titles[64][17]) {
    char path[FSX_PATH];
    if (!full(path, HOME "installed")) return -1;
    DIR *d = opendir(path);
    if (!d) return 0;
    int n = 0;
    for (struct dirent *e; n < 64 && (e = readdir(d));) {
        const size_t len = strlen(e->d_name);
        if (len < 20 || (strcmp(e->d_name + 16, ".txt") && strcmp(e->d_name + 16, ".txt.new"))) continue;
        char title[17];
        snprintf(title, sizeof title, "%.16s", e->d_name);
        int seen = !inst_title_ok(title);
        for (int i = 0; i < n; i++) seen |= !strcmp(titles[i], title);
        if (!seen) strcpy(titles[n++], title);
    }
    closedir(d);
    return n;
}

int inst_recover(void) {
    char titles[64][17];
    const int n = recorded(titles);
    int done = n < 0 ? -1 : 0;
    InstRecord *r = malloc(sizeof *r);
    for (int i = 0; r && i < n; i++) {
        const int have = inst_load(titles[i], r);
        if (have < 0) done = -1;
        if (have <= 0 || !strcmp(r->state, "installed")) continue;
        if (take_out(r, NULL, NULL, 0) != INST_OK) done = -1;
        if (done >= 0) done++;
    }
    free(r);
    return r ? done : -1;
}

// ---- installing
enum { TOP = sizeof CONTENTS - 1 + 16 + 1 };   // the length of "atmosphere/contents/<title id>/"

static int skipped(const char *name) {
    static const char *const names[] = {"patch.json", "patch.sig", "README.txt", "LICENSE.txt"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(name, names[i])) return 1;
    return 0;
}

// The card's file system drops dots and spaces at the end of a name and knows no capitals, so "login.txt." would be the login.
static int one_way(const char *name) {   // 1 when everybody takes this name for the same file
    if (!upd_zip_name_ok(name) || TOP + strlen(name) >= INST_NAME) return 0;
    for (const char *p = name; *p; p++) {
        const int first = p == name || p[-1] == '/', last = !p[1] || p[1] == '/';
        if ((unsigned char)*p >= 127 || strchr("*?\"<>|", *p) || (*p == ' ' && (first || last)) || (*p == '.' && last)) return 0;
    }
    return 1;
}

static int allowed(const char *name) {
    static const char *const programs[] = {".nro", ".nrr", ".nso"};
    const size_t n = strlen(name);
    if (!one_way(name)) return 0;
    if (!strncmp(name, "exefs/subsdk", 12)) return isdigit((unsigned char)name[12]) && !name[13];
    if (strncmp(name, "romfs/", 6) || !name[6] || !strcasecmp(name, LOGIN) || !strcasecmp(name, SERVER)) return 0;   // those two are the app's own
    for (size_t i = 0; i < sizeof programs / sizeof *programs; i++)
        if (!strcasecmp(name + n - 4, programs[i])) return 0;
    return 1;
}

static int inside(const char *path, const char *folder) {
    const size_t n = strlen(folder);
    return !strncasecmp(path, folder, n) && path[n] == '/';
}

// A file of the patch that another one needs as a folder, or that is in the way of the app's own two. The card can't have both. NULL: none.
static const char *clash(const InstRecord *r) {
    static const char *const own[] = {LOGIN, SERVER};
    char rel[INST_NAME];
    for (int i = 0; i < r->nfiles; i++) {
        const char *path = r->files[i].path;
        for (int k = 0; k < r->nfiles; k++)
            if (inside(r->files[k].path, path)) return path + TOP;
        for (size_t k = 0; k < sizeof own / sizeof *own; k++) {
            snprintf(rel, sizeof rel, CONTENTS "%s/%s", r->patch.title, own[k]);
            if (inside(rel, path) || inside(path, rel)) return path + TOP;
        }
    }
    return NULL;
}

// A file on the card where this one needs a folder: its length in `file`, or 0.
static int file_above(const char *file) {
    char rel[INST_NAME], path[FSX_PATH];
    snprintf(rel, sizeof rel, "%s", file);
    for (char *p = strchr(rel, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        if (full(path, rel) && fsx_kind(path) == 1) return (int)strlen(rel);
        *p = '/';
    }
    return 0;
}

static int add_dirs(InstRecord *r, const char *file) {
    char rel[INST_NAME], path[FSX_PATH];
    snprintf(rel, sizeof rel, "%s", file);
    for (char *p = strchr(rel, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        int known = !full(path, rel) || fsx_kind(path) == 2;
        for (int i = 0; i < r->ndirs; i++) known |= !strcasecmp(r->dirs[i], rel);
        if (!known) {
            if (r->ndirs >= INST_DIRS) return 0;
            strcpy(r->dirs[r->ndirs++], rel);
        }
        *p = '/';
    }
    return 1;
}

// What the patch holds, and what is in the way. Changes nothing on the card.
static InstResult plan(UpdZip *z, const InstRecord *old, int replace, InstRecord *r, char *why, size_t cap) {
    uint64_t total = 0;
    char path[FSX_PATH], hash[65];
    for (int i = 0; i < z->n; i++) {
        const UpdZipEntry *e = &z->e[i];
        if (e->name[strlen(e->name) - 1] == '/' || skipped(e->name)) continue;
        total += e->usize;
        char rel[INST_NAME] = "";
        if (allowed(e->name)) snprintf(rel, sizeof rel, CONTENTS "%s/%s", r->patch.title, e->name);
        if (!rel[0] || r->nfiles >= INST_FILES || total > PATCH_MAX || find(r->files, r->nfiles, rel)) {
            if (cap) snprintf(why, cap, "The patch holds something the app doesn't install: %.80s", e->name);
            return INST_BAD_PACKAGE;
        }
        char reason[120] = "";
        uint8_t *data = upd_zip_read(z, e, reason, sizeof reason), digest[32];
        if (!data) {
            if (cap) snprintf(why, cap, "The patch is damaged: %s", reason);
            return INST_BAD_PACKAGE;
        }
        UpdSha256 s;
        upd_sha256_init(&s);
        upd_sha256_update(&s, data, e->usize);
        upd_sha256_final(&s, digest);
        free(data);
        upd_hex(digest, 32, hash);
        copy_file(&r->files[r->nfiles++], rel, hash);
    }
    if (!r->nfiles) {
        say(why, cap, "The patch is empty.");
        return INST_BAD_PACKAGE;
    }
    const char *both = clash(r);
    if (both) {
        if (cap) snprintf(why, cap, "The patch needs a file and a folder of the same name: %.80s", both);
        return INST_BAD_PACKAGE;
    }
    if (old) {
        memcpy(r->backups, old->backups, sizeof r->backups);
        memcpy(r->dirs, old->dirs, sizeof r->dirs);
        r->nbackups = old->nbackups;
        r->ndirs = old->ndirs;
        for (int i = 0; i < old->nfiles; i++)
            if (!is_ours(r, old->files[i].path, old->files[i].hash)) r->olds[r->nolds++] = old->files[i];
    }
    for (int i = 0; i < r->nfiles; i++) {
        const char *rel = r->files[i].path;
        const int above = file_above(rel);
        if (above) {   // found here, not halfway through: an update would take the version before away too
            if (cap) snprintf(why, cap, "The patch needs a folder where the SD card has a file: %.*s%s", above, rel, old ? ". Remove the patch that is there now first." : "");
            return INST_BAD_PACKAGE;
        }
        if (!add_dirs(r, rel) || !full(path, rel)) {
            say(why, cap, "The patch has too many folders.");
            return INST_BAD_PACKAGE;
        }
        const int kind = fsx_kind(path);
        if (!kind) continue;
        if (kind == 1 && fsx_hash(path, hash) && is_ours(r, rel, hash)) continue;   // ours, or already the same
        if (cap) snprintf(why, cap, "%s", rel);
        if (kind != 1 || !hash[0] || find(r->backups, r->nbackups, rel) || r->nbackups >= INST_FILES) return INST_STUCK;
        if (!replace) return INST_CONFLICT;
        copy_file(&r->backups[r->nbackups++], rel, hash);
    }
    return INST_OK;
}

static int carry_out(UpdZip *z, InstRecord *r) {
    char path[FSX_PATH], saved[FSX_PATH], tmp[FSX_PATH], hash[65];
    strcpy(r->state, "installing");
    if (!record_write(r) || !scratch_path(tmp) || !fsx_mkdirs(tmp)) return 0;
    for (int i = 0; i < r->nbackups; i++) {
        const InstFile *b = &r->backups[i];
        if (!backup_path(saved, r->patch.title, b) || !full(path, b->path)) return 0;
        if (fsx_hash(saved, hash) && !strcmp(hash, b->hash)) continue;
        if (!fsx_mkdirs(saved) || !fsx_copy(path, saved, b->hash)) return 0;
    }
    for (int i = 0; i < r->nfiles; i++) {
        const InstFile *f = &r->files[i];
        if (!full(path, f->path)) return 0;
        if (fsx_hash(path, hash) && !strcmp(hash, f->hash)) continue;
        const UpdZipEntry *e = upd_zip_find(z, f->path + TOP);
        uint8_t *data = e ? upd_zip_read(z, e, NULL, 0) : NULL;
        const int ok = data && fsx_mkdirs(path) && fsx_write(tmp, data, e->usize) && fsx_remove(path) && fsx_move(tmp, path);
        free(data);
        if (!ok || !fsx_hash(path, hash) || strcmp(hash, f->hash)) return 0;
    }
    // What only the version before had.
    for (int i = 0; i < r->nolds; i++) {
        const InstFile *o = &r->olds[i];
        if (find(r->files, r->nfiles, o->path) || !full(path, o->path)) continue;
        if (fsx_hash(path, hash) && !strcmp(hash, o->hash) && !fsx_remove(path)) return 0;
        const InstFile *b = find(r->backups, r->nbackups, o->path);
        if (b && !fsx_kind(path) && !put_back(r->patch.title, b)) return 0;
    }
    int n = 0;
    InstFile done[INST_FILES];
    int ndone = 0;
    for (int i = 0; i < r->nbackups; i++) {
        if (find(r->files, r->nfiles, r->backups[i].path)) r->backups[n++] = r->backups[i];
        else done[ndone++] = r->backups[i];
    }
    r->nbackups = n;
    r->nolds = 0;
    strcpy(r->state, "installed");
    if (!record_write(r)) return 0;
    for (int i = 0; i < ndone; i++)
        if (full(path, done[i].path) && backup_path(saved, r->patch.title, &done[i]) && fsx_hash(path, hash) &&
            !strcmp(hash, done[i].hash))
            fsx_remove(saved);
    return 1;
}

InstResult inst_install(const Patch *p, const char *link, const char *zip, int replace, char *why, size_t cap) {
    say(why, cap, "");
    if (!inst_title_ok(p->title)) {
        say(why, cap, "The patch names a game wrongly.");
        return INST_BAD_PACKAGE;
    }
    char reason[120] = "";
    FILE *f = fopen(zip, "rb");
    UpdZip z;
    if (!f || !upd_zip_open(&z, f, reason, sizeof reason)) {
        if (cap) snprintf(why, cap, "The patch is damaged: %s", f ? reason : "it can't be opened");
        return INST_BAD_PACKAGE;
    }
    InstResult result = INST_DISK;
    InstRecord *old = calloc(1, sizeof *old), *r = calloc(1, sizeof *r);
    int have = old && r ? inst_load(p->title, old) : -1;
    if (have > 0 && strcmp(old->state, "installed")) have = take_out(old, NULL, why, cap) == INST_OK ? 0 : -1;
    if (have < 0) {
        if (!why[0]) say(why, cap, "The app's record of this game can't be read.");
    } else {
        r->patch = *p;
        snprintf(r->link, sizeof r->link, "%s", link);
        result = plan(&z, have ? old : NULL, replace, r, why, cap);
        char login[FSX_PATH];
        const int elsewhere = have && (strcmp(old->patch.app, p->app) || strcmp(old->patch.servers, p->servers));
        if (result == INST_OK && elsewhere && (!login_path(login, p->title) || !fsx_remove(login))) {   // that key is for another app, or was for a patch of the list
            say(why, cap, "The SD card can't be written.");
            result = INST_DISK;
        }
        if (result == INST_OK && !carry_out(&z, r)) {
            say(why, cap, "The SD card refused a change. What was done was taken back.");
            take_out(r, NULL, NULL, 0);
            result = INST_DISK;
        }
    }
    free(old);
    free(r);
    upd_zip_close(&z);
    return result;
}

// ---- the player's login, and the server they play on
static int put_own(InstRecord *r, const char *which, const char *text) {
    char rel[INST_NAME], tmp[FSX_PATH], path[FSX_PATH];
    if (!own_path(path, r->patch.title, which)) return 0;
    char *have = fsx_read(path, 1024, NULL);
    const int same = have && !strcmp(have, text), dirs = r->ndirs;
    if (have) memset(have, 0, strlen(have));
    free(have);
    if (same) return 1;
    snprintf(rel, sizeof rel, CONTENTS "%s/%s", r->patch.title, which);
    // The folders are written down before they are made, like an install's.
    return add_dirs(r, rel) && (r->ndirs == dirs || record_write(r)) && scratch_path(tmp) && fsx_mkdirs(tmp) && fsx_mkdirs(path) &&
           fsx_write(tmp, text, strlen(text)) && fsx_remove(path) && fsx_move(tmp, path);
}

int inst_share_login(const char *text, const char *own) {
    char titles[64][17], path[FSX_PATH], line[160];
    const int n = recorded(titles);
    InstRecord *r = malloc(sizeof *r);
    int ok = n >= 0 && r;
    for (int i = 0; r && i < n; i++) {
        const int have = inst_load(titles[i], r);
        if (!login_path(path, titles[i])) ok = 0;
        else if (have == 1 && own && r->patch.login && r->patch.app[0]) continue;
        else if (have == 1 && own && r->patch.login && !strcmp(r->state, "installed")) {
            char *is = text ? NULL : fsx_read(path, 1024, NULL);
            snprintf(line, sizeof line, "\nkey=%s\n", own);
            if (text) ok = put_own(r, LOGIN, text) && ok;
            else if (is && strstr(is, line)) ok = fsx_remove(path) && ok;   // from a test build
            if (is) memset(is, 0, strlen(is));
            free(is);
        } else ok = fsx_remove(path) && ok;
    }
    memset(line, 0, sizeof line);
    free(r);
    return ok;
}

int inst_give_login(const char *title, const char *text) {
    char path[FSX_PATH];
    if (!text) return login_path(path, title) && fsx_remove(path);
    InstRecord *r = malloc(sizeof *r);
    const int ok = r && inst_load(title, r) == 1 && !strcmp(r->state, "installed") && r->patch.login && put_own(r, LOGIN, text);
    free(r);
    return ok;
}

int inst_give_server(const char *title, const char *text) {
    char path[FSX_PATH];
    InstRecord *r = malloc(sizeof *r);
    int ok = r && inst_load(title, r) == 1 && !strcmp(r->state, "installed");
    if (ok && text) ok = r->patch.servers[0] && put_own(r, SERVER, text);
    else if (ok) ok = own_path(path, title, SERVER) && fsx_remove(path);
    free(r);
    return ok;
}

int inst_login_is(const char *title, const char *name, const char *uid) {
    char path[FSX_PATH], one[80], two[48];
    char *text = login_path(path, title) ? fsx_read(path, 1024, NULL) : NULL;
    snprintf(one, sizeof one, "\nname=%s\n", name);
    snprintf(two, sizeof two, "\nuid=%s\n", uid);
    const int is = text && strstr(text, one) && strstr(text, two);
    if (text) memset(text, 0, strlen(text));
    free(text);
    return is;
}

// ---- links of patches that were removed
static int link_path(char out[FSX_PATH], const char *title) {
    char rel[80];
    snprintf(rel, sizeof rel, HOME "removed/%s.txt", title);
    return inst_title_ok(title) && full(out, rel);
}

int inst_old_link(const char *title, char out[LINK_SIZE]) {
    char path[FSX_PATH];
    char *text = link_path(path, title) ? fsx_read(path, LINK_SIZE, NULL) : NULL;
    const int ok = text && link_read(text, out);
    if (!ok) out[0] = 0;
    free(text);
    return ok;
}

int inst_keep_link(const char *title, const char *link) {
    char path[FSX_PATH];
    return link_path(path, title) && fsx_mkdirs(path) && fsx_write(path, link, strlen(link));
}
