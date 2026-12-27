// SPDX-License-Identifier: AGPL-3.0-or-later
#include "patch.h"

#include "fsx.h"
#include "install.h"
#include "names.h"
#include "online/nx_json.h"
#include "updater/upd_crypto.h"
#include "updater/upd_semver.h"
#include "updater/upd_zip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SIGNED_HEAD "infinity patch 1\n"
enum { ENTRIES = 128, TEXT_MAX = 16 * 1024 };

// ---- links
#ifdef INF_TEST_BUILD
static int home_address(const char *host) {
    unsigned a, b, c, d;
    char end;
    if (sscanf(host, "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &end) != 5 || !strchr(":/", end)) return 0;
    if (a > 255 || b > 255 || c > 255 || d > 255) return 0;
#ifdef INF_TEST_LOOPBACK   // the preview on a PC
    if (a == 127) return 1;
#endif
    return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}
#endif

int link_read(const char *typed, char out[LINK_SIZE]) {
    while (*typed == ' ') typed++;
    size_t n = strlen(typed);
    while (n && typed[n - 1] == ' ') n--;
    const int bare = !strstr(typed, "://");
    out[0] = 0;
    if (!n || n + 8 >= LINK_SIZE) return 0;
    snprintf(out, LINK_SIZE, "%s%.*s", bare ? "https://" : "", (int)n, typed);
    int ok = 1;
    for (const char *p = out; *p; p++)
        if ((unsigned char)*p <= ' ' || (unsigned char)*p >= 127 || strchr("\"<>\\^`{|}", *p)) ok = 0;
    const char *host = !strncmp(out, "https://", 8) ? out + 8 : NULL;
#ifdef INF_TEST_BUILD
    if (!strncmp(out, "http://", 7) && home_address(out + 7)) host = out + 7;
#endif
    // A name before '@' is a login, and makes an address look like another one.
    ok = ok && host && *host && !strchr("/?#", *host) && !memchr(host, '@', strcspn(host, "/"));
    if (!ok) out[0] = 0;
    return ok;
}

void link_host(const char *link, char *out, size_t cap) {
    const char *host = strstr(link, "://");
    host = host ? host + 3 : link;
    snprintf(out, cap, "%.*s", (int)strcspn(host, "/?#"), host);
}

int link_owner(const char *link, char *out, size_t cap) {
    static const char *const homes[] = {"https://github.com/", "https://codeberg.org/"};
    out[0] = 0;
    for (size_t i = 0; i < sizeof homes / sizeof *homes; i++) {
        if (strncasecmp(link, homes[i], strlen(homes[i]))) continue;
        const char *owner = link + strlen(homes[i]);
        const size_t n = strcspn(owner, "/"), repo = owner[n] ? strcspn(owner + n + 1, "/") : 0;
        // Only plain letters, and no "/../", which would lead to somebody else's release behind this owner's name.
        if (n && n < cap && repo && !strncmp(owner + n + 1 + repo, "/releases/download/", 19) && !strstr(owner, "/.") && owner[0] != '.' &&
            strspn(owner, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.+/") == strlen(owner))
            snprintf(out, cap, "%.*s", (int)n, owner);
    }
    return out[0] != 0;
}

// ---- the zip
static int refuse(char *why, size_t cap, const char *text) {
    if (cap) snprintf(why, cap, "%s", text);
    return 0;
}

int patch_plain(const char *s) {   // no line breaks above all: these texts go into the record, one to a line
    if (!*s) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < ' ' || *s == 127) return 0;
    return 1;
}

static char *read_text(UpdZip *z, const UpdZipEntry *e) {
    char *text = e->usize <= TEXT_MAX ? (char *)upd_zip_read(z, e, NULL, 0) : NULL;
    if (!text) return NULL;
    text[e->usize] = 0;   // upd_zip_read keeps a byte free for it
    if (strlen(text) == e->usize) return text;
    free(text);
    return NULL;
}

// NULL, or the field that is wrong.
static const char *read_fields(const char *top, Patch *p) {
    UpdSemVer version;
    if (!nxj_str(nxj_get(top, "name"), p->name, sizeof p->name) || !patch_plain(p->name)) return "name";
    if (!nxj_str(nxj_get(top, "version"), p->version, sizeof p->version) || !upd_semver_parse(p->version, &version) || strchr(p->version, '+'))
        return "version";   // what follows a '+' doesn't count when two are compared
    if (!nxj_str(nxj_get(top, "game_id"), p->title, sizeof p->title) || !inst_title_ok(p->title)) return "game_id";
    for (char *c = p->title; *c; c++)
        if (*c >= 'a' && *c <= 'f') *c = (char)(*c - 'a' + 'A');   // the folder's usual spelling
    for (const char *v = nxj_first(nxj_get(top, "game_versions")); v; v = nxj_next(v)) {
        if (p->nversions >= PATCH_VERSIONS || !nxj_str(v, p->versions[p->nversions], sizeof p->versions[0]) ||
            !patch_plain(p->versions[p->nversions]))
            return "game_versions";
        p->nversions++;
    }
    if (!p->nversions) return "game_versions";
    if (nxj_get(top, "login") && !nxj_bool(nxj_get(top, "login"), &p->login)) return "login";
    if (nxj_get(top, "servers") && (!nxj_str(nxj_get(top, "servers"), p->servers, sizeof p->servers) || (p->servers[0] && !names_id_ok(p->servers))))
        return "servers";   // "" is the same as none, as in the list
    return NULL;
}

static int by_name(const void *a, const void *b) {
    return strcmp((*(const UpdZipEntry *const *)a)->name, (*(const UpdZipEntry *const *)b)->name);
}

// What is signed: SIGNED_HEAD, then "<sha256>  <name>" for every file but patch.sig, sorted by name.
static int check_signature(UpdZip *z, const char *sig, char signer[48]) {
    char key[64], value[120];
    uint8_t k[33], s[65], digest[32];
    const UpdZipEntry *order[ENTRIES];
    size_t room = sizeof SIGNED_HEAD, at;
    int n = 0, ok = 1;
    if (sscanf(sig, "%63s %119s", key, value) != 2 || strlen(key) >= 48 || upd_b64url_decode(key, k, sizeof k) != 32 ||
        upd_b64url_decode(value, s, sizeof s) != 64)
        return 0;
    for (int i = 0; i < z->n; i++) {
        const UpdZipEntry *e = &z->e[i];
        if (!strcmp(e->name, "patch.sig") || e->name[strlen(e->name) - 1] == '/') continue;
        order[n++] = e;
        room += 64 + 2 + strlen(e->name) + 1;
    }
    qsort(order, (size_t)n, sizeof *order, by_name);
    char *text = malloc(room);
    if (!text) return 0;
    at = (size_t)snprintf(text, room, "%s", SIGNED_HEAD);
    for (int i = 0; i < n && ok; i++) {
        uint8_t *data = upd_zip_read(z, order[i], NULL, 0);
        if (!data) {
            ok = 0;
            break;
        }
        UpdSha256 h;
        upd_sha256_init(&h);
        upd_sha256_update(&h, data, order[i]->usize);
        upd_sha256_final(&h, digest);
        free(data);
        char hex[65];
        upd_hex(digest, 32, hex);
        at += (size_t)snprintf(text + at, room - at, "%s  %s\n", hex, order[i]->name);
    }
    ok = ok && upd_ed25519_verify(k, text, at, s);
    free(text);
    if (ok) strcpy(signer, key);
    return ok;
}

static int read_zip(UpdZip *z, Patch *out, char *why, size_t cap) {
    uint64_t total = 0;
    for (int i = 0; i < z->n; i++) total += z->e[i].usize;
    if (z->n > ENTRIES || total > PATCH_MAX) return refuse(why, cap, "The patch is larger than the app allows.");
    const UpdZipEntry *manifest = upd_zip_find(z, "patch.json"), *sig = upd_zip_find(z, "patch.sig");
    if (!manifest) return refuse(why, cap, "The link leads to a zip, but not to a patch: it has no patch.json.");
    char *text = read_text(z, manifest);
    const char *top = text ? nxj_value(text) : NULL, *wrong = "infinity_patch";
    int64_t format = 0;
    int ok = 0;
    if (nxj_is_object(top) && nxj_int(nxj_get(top, "infinity_patch"), &format)) wrong = format == 1 ? read_fields(top, out) : NULL;
    if (wrong) {
        if (cap) snprintf(why, cap, "The patch isn't finished. Its patch.json has something wrong at \"%s\".", wrong);
    } else if (format != 1) {
        refuse(why, cap, "This patch needs a newer version of the app.");
    } else {
        ok = 1;
    }
    free(text);
    if (!ok || !sig) return ok;
    text = read_text(z, sig);
    ok = text && check_signature(z, text, out->signer);
    free(text);
    return ok ? 1 : refuse(why, cap, "The patch's signature is wrong. It was changed on the way, or it isn't finished.");
}

int patch_read(const char *zip, Patch *out, char *why, size_t cap) {
    memset(out, 0, sizeof *out);
    UpdZip z;
    FILE *f = fopen(zip, "rb");
    if (!f || !fsx_hash(zip, out->hash)) {
        if (f) fclose(f);
        return refuse(why, cap, "The SD card can't be read.");
    }
    if (!upd_zip_open(&z, f, NULL, 0))
        return refuse(why, cap, "The link doesn't lead to a zip. Use the link of the file itself, not of the page that shows it.");
    const int ok = read_zip(&z, out, why, cap);
    upd_zip_close(&z);
    return ok;
}

int patch_fits(const Patch *p, const char *game_version) {
    for (int i = 0; i < p->nversions; i++)
        if (!strcmp(p->versions[i], game_version)) return 1;
    return !p->nversions;
}

void patch_versions(const Patch *p, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < p->nversions && n < cap; i++) n += (size_t)snprintf(out + n, cap - n, "%s%s", i ? ", " : "", p->versions[i]);
}

int patch_print(const Patch *p, char out[24]) {
    uint8_t k[33], digest[32];
    char hex[65];
    out[0] = 0;
    if (upd_b64url_decode(p->signer, k, sizeof k) != 32) return 0;
    UpdSha256 s;
    upd_sha256_init(&s);
    upd_sha256_update(&s, k, 32);
    upd_sha256_final(&s, digest);
    upd_hex(digest, 32, hex);
    snprintf(out, 24, "%.4s %.4s %.4s %.4s", hex, hex + 4, hex + 8, hex + 12);
    return 1;
}
