// SPDX-License-Identifier: AGPL-3.0-or-later
#include "list.h"

#include "fsx.h"
#include "install.h"
#include "names.h"
#include "online/nx_json.h"
#include "seal.h"
#include "updater/upd_crypto.h"
#include "updater/upd_semver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int app_ok(const char *s) {   // it becomes part of an address
    return *s && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == strlen(s);
}

static int read_hash(const char *v, char out[65]) {
    if (nxj_str(v, out, 65) && strlen(out) == 64 && strspn(out, "0123456789abcdef") == 64) return 1;
    out[0] = 0;
    return 0;
}

static void read_line(const char *v, char *out, size_t cap) {   // cut where it is too long. Never a line break
    if (!nxj_text(v, out, cap)) out[0] = 0;
    for (; *out; out++)
        if ((unsigned char)*out < ' ' || *out == 127) *out = ' ';
}

static int read_title(const char *v, char out[17]) {
    if (!nxj_str(v, out, 17) || !inst_title_ok(out)) return 0;
    for (; *out; out++)
        if (*out >= 'a' && *out <= 'f') *out = (char)(*out - 'a' + 'A');
    return 1;
}

static int read_offer(const char *v, ListItem *t) {
    Patch *p = &t->patch;
    UpdSemVer version;
    uint8_t key[33];
    char link[LINK_SIZE], game[17], seal[96];
    int64_t format = 0;
    if (!nxj_int(nxj_get(v, "patchFormat"), &format) || format != 1) return 0;   // for a newer app
    if (!nxj_str(nxj_get(v, "name"), p->name, sizeof p->name) || !patch_plain(p->name)) return 0;
    if (!nxj_str(nxj_get(v, "version"), p->version, sizeof p->version) || !upd_semver_parse(p->version, &version) || strchr(p->version, '+')) return 0;
    for (const char *g = nxj_first(nxj_get(v, "gameVersions")); g; g = nxj_next(g)) {
        if (p->nversions >= PATCH_VERSIONS || !nxj_str(g, p->versions[p->nversions], sizeof p->versions[0]) || !patch_plain(p->versions[p->nversions])) return 0;
        p->nversions++;
    }
    if (!p->nversions || !read_hash(nxj_get(v, "sha256"), p->hash)) return 0;
    if (!nxj_str(nxj_get(v, "signer"), p->signer, sizeof p->signer) || upd_b64url_decode(p->signer, key, sizeof key) != 32) return 0;
    if (nxj_get(v, "login") && !nxj_bool(nxj_get(v, "login"), &p->login)) return 0;
    if (nxj_get(v, "servers") && (!nxj_str(nxj_get(v, "servers"), p->servers, sizeof p->servers) || (p->servers[0] && !names_id_ok(p->servers)))) return 0;   // "": no choice
    if (!nxj_str(nxj_get(v, "url"), link, sizeof link) || !link_read(link, t->link)) return 0;
    if (!nxj_int(nxj_get(v, "size"), &t->size) || t->size < 1 || t->size > PATCH_MAX) return 0;
    if (!nxj_str(nxj_get(v, "gameId"), game, sizeof game) || !nxj_str(nxj_get(v, "seal"), seal, sizeof seal) || !seal_passes(p->app, p->version, p->hash, t->size, game, seal)) return 0;
    nxj_bool(nxj_get(v, "verified"), &t->verified);
    read_line(nxj_get(v, "developer"), t->developer, sizeof t->developer);
    read_line(nxj_get(v, "about"), t->about, sizeof t->about);
    read_hash(nxj_get(v, "picture"), t->picture);
    return 1;
}

typedef struct {
    ListItem *all;
    int n, room;
} Items;

static int add(Items *to, const ListItem *t) {
    if (to->n == to->room) {
        ListItem *more = realloc(to->all, (size_t)(to->room * 2) * sizeof *more);
        if (!more) return 0;
        to->all = more, to->room *= 2;
    }
    to->all[to->n++] = *t;
    return 1;
}

// What was taken back: the files that are named, or all of the app. An app that is only paused is the second kind.
static void read_gone(const char *v, ListItem *t, Items *to) {
    char scope[16];
    if (!nxj_str(nxj_get(v, "scope"), scope, sizeof scope)) return;
    if (!nxj_str(nxj_get(v, "name"), t->patch.name, sizeof t->patch.name) || !patch_plain(t->patch.name)) snprintf(t->patch.name, sizeof t->patch.name, "%s", t->patch.app);
    read_line(nxj_get(v, "reason"), t->about, sizeof t->about);
    t->gone = !strcmp(scope, "version") ? 1 : !strcmp(scope, "app") ? 2 : 0;
    if (t->gone == 2) add(to, t);
    if (t->gone != 1) return;
    for (const char *h = nxj_first(nxj_get(v, "sha256")); h; h = nxj_next(h))
        if (read_hash(h, t->patch.hash)) add(to, t);
}

// An app may be there twice for a while, as what it was called and as what it is called now. Then the one of now says how things are. What was
// withdrawn for good stays so.
static int outdated(const Items *all, const ListItem *t) {
    if (t->gone == 1 || !strcmp(names_now(t->patch.app), t->patch.app)) return 0;
    for (int i = 0; i < all->n; i++) {
        const ListItem *o = &all->all[i];
        if (!o->gone && !strcmp(o->patch.app, names_now(t->patch.app)) && (t->gone || !strcmp(o->patch.title, t->patch.title))) return 1;
    }
    return 0;
}

static int has(const Items *all, const Patch *p) {
    for (int i = 0; i < all->n; i++)
        if (!all->all[i].gone && !strcmp(all->all[i].patch.app, p->app) && !strcmp(all->all[i].patch.title, p->title)) return 1;
    return 0;
}

int list_read(const char *text, int (*wanted)(const char *title), ListItem **out) {
    const char *top = nxj_value(text), *all = nxj_get(top, "patches");
    int64_t format = 0;
    char platform[16];
    *out = NULL;
    if (!nxj_is_object(top) || !nxj_end(top) || !nxj_int(nxj_get(top, "format"), &format)) return LIST_NOT;
    if (format != 1) return LIST_NEWER;
    if (!nxj_is_array(all) || !nxj_str(nxj_get(top, "platform"), platform, sizeof platform) || strcmp(platform, "switch")) return LIST_NOT;
    Items to = {malloc(16 * sizeof(ListItem)), 0, 16};
    if (!to.all) return LIST_NOT;
    for (const char *v = nxj_first(all); v; v = nxj_next(v)) {
        ListItem t;
        char state[16];
        memset(&t, 0, sizeof t);
        if (!nxj_str(nxj_get(v, "state"), state, sizeof state) || !nxj_str(nxj_get(v, "app"), t.patch.app, sizeof t.patch.app) || !app_ok(t.patch.app)) continue;
        if (!strcmp(state, "withdrawn") || !strcmp(state, "paused")) read_gone(v, &t, &to);
        if (!strcmp(state, "ok") && read_title(nxj_get(v, "gameId"), t.patch.title) && (!wanted || wanted(t.patch.title)) &&
            !has(&to, &t.patch) && read_offer(v, &t))
            add(&to, &t);
    }
    int n = 0;
    for (int i = 0; i < to.n; i++)   // none that is moved over makes another one outdated
        if (!outdated(&to, &to.all[i])) to.all[n++] = to.all[i];
    *out = to.all;
    return n;
}

int list_find(const ListItem *list, int n, const char *app, const char *title) {
    for (int i = 0; i < n; i++)
        if (!list[i].gone && names_same(list[i].patch.app, app) && !strcmp(list[i].patch.title, title)) return i;
    return -1;
}

int list_gone(const ListItem *list, int n, const Patch *p) {
    for (int i = 0; i < n; i++) {
        const ListItem *t = &list[i];
        const int own = names_same(t->patch.app, p->app);
        // Two apps can have the same file, and neither takes back the other's. One from a link has no app: any of them says it.
        if (t->gone == 1 && (own || !p->app[0]) && !strcmp(t->patch.hash, p->hash)) return i;
        if (t->gone == 2 && own) return i;
    }
    return -1;
}

const char *list_differs(const ListItem *want, const Patch *is) {
    const Patch *p = &want->patch;
    if (strcmp(p->hash, is->hash)) return "content";
    if (strcmp(p->title, is->title)) return "game";
    if (strcmp(p->version, is->version)) return "version";
    if (strcmp(p->signer, is->signer)) return "signature";
    if (p->login != is->login) return "sign-in";
    if (!names_same(p->servers, is->servers)) return "servers";
    int same = p->nversions == is->nversions;
    for (int i = 0; i < p->nversions && same; i++) same = patch_fits(is, p->versions[i]);
    return same ? NULL : "game versions";
}

// ---- the highest versions: "<app> <game>=<version>" lines
#define VERSIONS "config/infinity/versions.txt"
enum { VERSIONS_MAX = 256 * 1024 };

static char *versions(char path[FSX_PATH]) { return inst_path(path, FSX_PATH, VERSIONS) ? fsx_state_read(path, VERSIONS_MAX) : NULL; }

// The version in a line about p, also when its app had another name then. NULL: the line is about something else.
static const char *version_of(const char *line, const Patch *p) {
    char app[sizeof p->app];
    const size_t n = strcspn(line, " \r\n"), title = strlen(p->title);
    if (line[n] != ' ' || n >= sizeof app || strncmp(line + n + 1, p->title, title) || line[n + 1 + title] != '=') return NULL;
    snprintf(app, sizeof app, "%.*s", (int)n, line);
    return names_same(app, p->app) ? line + n + 1 + title + 1 : NULL;
}

static int highest(const char *text, const Patch *p, char out[UPD_SEMVER_TEXT]) {
    out[0] = 0;
    for (const char *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        const char *v = version_of(line, p);
        const size_t size = v ? strcspn(v, "\r\n") : 0;
        char is[UPD_SEMVER_TEXT];
        if (!size || size >= sizeof is) continue;
        snprintf(is, sizeof is, "%.*s", (int)size, v);
        if (!out[0] || upd_semver_older(out, is)) strcpy(out, is);
    }
    return out[0] != 0;
}

int list_reach(const Patch *p) {
    char path[FSX_PATH], was[UPD_SEMVER_TEXT], *old = versions(path), *text;
    UpdSemVer v;
    if (!p->app[0] || !upd_semver_parse(p->version, &v) || (highest(old, p, was) && !upd_semver_older(was, p->version))) {
        free(old);
        return 1;   // nothing new
    }
    if (!(text = malloc((old ? strlen(old) : 0) + sizeof *p + 16))) {
        free(old);
        return 0;
    }
    size_t n = (size_t)sprintf(text, "v=1\n");
    for (char *line = old ? strtok(old, "\n") : NULL; line; line = strtok(NULL, "\n"))
        if (strcmp(line, "v=1") && !version_of(line, p)) n += (size_t)sprintf(text + n, "%s\n", line);
    sprintf(text + n, "%s %s=%s\n", p->app, p->title, p->version);
    const int ok = path[0] && fsx_mkdirs(path) && fsx_state_write(path, text);
    free(text);
    free(old);
    return ok;
}

int list_drop_older(ListItem *list, int n) {
    char path[FSX_PATH], was[UPD_SEMVER_TEXT], *text = versions(path);
    int left = 0;
    for (int i = 0; i < n; i++)
        if (list[i].gone || !highest(text, &list[i].patch, was) || !upd_semver_older(list[i].patch.version, was)) {
            if (left != i) list[left] = list[i];
            left++;
        }
    free(text);
    return left;
}

// ---- the community mods that the player said yes to: "<app> <developer>" lines
#define AGREED "config/infinity/community.txt"
enum { AGREED_MAX = 64 * 1024, AGREED_LINE = 140 };

int list_agreed(const char *app, const char *developer) {
    char path[FSX_PATH], *text = inst_path(path, FSX_PATH, AGREED) ? fsx_state_read(path, AGREED_MAX) : NULL;
    int found = 0;
    for (char *line = text ? strtok(text, "\n") : NULL; line && !found; line = strtok(NULL, "\n")) {
        char *whose = strchr(line, ' ');
        if (!whose) continue;
        *whose++ = 0;
        found = !strcmp(whose, developer) && names_same(line, app);
    }
    free(text);
    return found;
}

int list_agree(const char *app, const char *developer) {
    char path[FSX_PATH];
    if (list_agreed(app, developer)) return 1;
    if (!inst_path(path, FSX_PATH, AGREED)) return 0;
    char *old = fsx_state_read(path, AGREED_MAX - AGREED_LINE), *text = malloc((old ? strlen(old) : 4) + AGREED_LINE + 1);
    if (text) sprintf(text, "%s%.63s %.63s\n", old ? old : "v=1\n", app, developer);
    const int ok = text && fsx_mkdirs(path) && fsx_state_write(path, text);
    free(text);
    free(old);
    return ok;
}

int list_picture_ok(const void *data, size_t n) {
    static const uint8_t head[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 1, 0, 0, 0, 1, 0};   // 256 by 256
    const uint8_t *b = data;
    if (n < 33 || memcmp(b, head, sizeof head) ) return 0;
    return b[24] == 8;
}
