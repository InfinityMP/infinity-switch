// SPDX-License-Identifier: AGPL-3.0-or-later
#include "server.h"

#include "account.h"
#include "fsx.h"
#include "install.h"
#include "online/nx_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define CHOICES "config/infinity/servers.txt"
enum { CHOICES_MAX = 128 * 1024 };

// ---- what the directory says
// "http(s)://host[:port]" and nothing more, as the directory itself demands it. Kept to the letter: a pass names the server by it.
static int address_ok(const char *s) {
    const char *host = !strncmp(s, "https://", 8) ? s + 8 : !strncmp(s, "http://", 7) ? s + 7 : "";
    const size_t n = strcspn(host, ":");
    if (!n || strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != n) return 0;
    if (!host[n]) return 1;
    const char *port = host + n + 1;
    const size_t digits = strspn(port, "0123456789");
    return digits && digits <= 5 && !port[digits] && atoi(port) > 0 && atoi(port) < 65536;
}

static void read_line(const char *v, char *out, size_t cap) {   // cut where it is too long. Never a line break
    if (!nxj_text(v, out, cap)) out[0] = 0;
    for (; *out; out++)
        if ((unsigned char)*out < ' ' || *out == 127) *out = ' ';
}

static int count(const char *v) {
    int64_t n = 0;
    return !nxj_int(v, &n) || n < 0 ? 0 : n > 100000 ? 100000 : (int)n;
}

int srv_find(const Server *list, int n, const char *address) {
    for (int i = 0; i < n; i++)
        if (!strcasecmp(list[i].address, address)) return i;
    return -1;
}

int srv_read(const char *text, Server **out) {
    const char *top = nxj_value(text), *items = nxj_get(top, "items");
    char kind[16];
    int n = 0, room = 0;
    *out = NULL;
    if (!nxj_is_object(top) || !nxj_end(top) || !nxj_is_array(items) || !nxj_str(nxj_get(top, "kind"), kind, sizeof kind) || strcmp(kind, "server")) return SRV_NOT;
    for (const char *v = nxj_first(items); v; v = nxj_next(v)) room++;
    Server *list = calloc((size_t)room + 1, sizeof *list);
    if (!list) return SRV_NOT;
    for (const char *v = nxj_first(items); v; v = nxj_next(v)) {
        Server *s = &list[n];
        memset(s, 0, sizeof *s);
        s->ms = SRV_UNKNOWN;
        if (!nxj_str(nxj_get(v, "endpoint"), s->address, sizeof s->address) || !address_ok(s->address) || srv_find(list, n, s->address) >= 0) continue;
        if (nxj_get(v, "identity") && (!nxj_str(nxj_get(v, "identity"), s->identity, sizeof s->identity) || !address_ok(s->identity))) continue;
        read_line(nxj_get(v, "name"), s->name, sizeof s->name);
        if (!s->name[0]) srv_place(s->address, s->name, sizeof s->name, NULL);
        read_line(nxj_get(v, "region"), s->region, sizeof s->region);
        s->players = count(nxj_get(v, "players"));
        s->capacity = count(nxj_get(v, "capacity"));
        nxj_bool(nxj_get(v, "official"), &s->official);
        n++;
    }
    *out = list;
    return n;
}

int srv_keep(Server **list, int n, const ServerChoice *in_use, const char *identity) {
    int at = srv_find(*list, n, in_use->address);
    if (n < 0) n = 0;
    if (!in_use->address[0]) return n;
    if (at < 0) {
        Server *more = realloc(*list, ((size_t)n + 1) * sizeof *more);
        if (!more) return n;
        *list = more;
        at = n++;
        memset(&more[at], 0, sizeof *more);
        memcpy(more[at].address, in_use->address, sizeof more[at].address);
        memcpy(more[at].name, in_use->name, sizeof more[at].name);
        snprintf(more[at].identity, sizeof more[at].identity, "%s", identity ? identity : "");
        more[at].ms = SRV_UNKNOWN;
        more[at].unlisted = 1;
    }
    const Server used = (*list)[at];
    memmove(*list + 1, *list, (size_t)at * sizeof used);
    (*list)[0] = used;
    return n;
}

void srv_place(const char *address, char *host, size_t cap, int *port) {
    const char *at = strstr(address, "://");
    at = at ? at + 3 : address;
    const size_t n = strcspn(at, ":/");
    if (host) snprintf(host, cap, "%.*s", (int)n, at);
    if (port) *port = at[n] == ':' ? atoi(at + n + 1) : strncmp(address, "http://", 7) ? 443 : 80;
}

// ---- which one
int srv_usable(const Server *s, const char *identity) { return !identity || (s->identity[0] && account_same_server(s->identity, identity)); }

static int rank(const Server *s) { return s->unlisted ? 3 : s->ms >= 0 ? 0 : s->ms == SRV_UNKNOWN ? 1 : 2; }

static int before(const Server *a, const Server *b, const char *identity) {
    const int ua = srv_usable(a, identity), ub = srv_usable(b, identity);
    if (ua != ub) return ua;
    const int pa = rank(a), pb = rank(b);
    if (pa != pb) return pa < pb;
    if (a->official != b->official) return a->official;
    if (a->ms != b->ms) return a->ms < b->ms;
    return strcasecmp(a->name, b->name) < 0;
}

void srv_sort(Server *list, int n, const char *identity) {
    for (int i = 1; i < n; i++) {
        const Server s = list[i];
        int k = i;
        for (; k > 0 && before(&s, &list[k - 1], identity); k--) list[k] = list[k - 1];
        list[k] = s;
    }
}

int srv_automatic(const Server *list, int n, const char *identity) { return n > 0 && !rank(&list[0]) && srv_usable(&list[0], identity) ? 0 : -1; }

// ---- what the card remembers
static int belongs(const char *line, const char *id) {   // "<id>.<field>=<value>", also under a name that the game had before
    char whose[SRV_ID];
    const size_t n = strcspn(line, ".");
    if (!line[n] || n >= sizeof whose) return 0;
    snprintf(whose, sizeof whose, "%.*s", (int)n, line);
    return names_same(whose, id);
}

static char *read_choices(char path[FSX_PATH]) { return inst_path(path, FSX_PATH, CHOICES) ? fsx_state_read(path, CHOICES_MAX) : NULL; }

void srv_choice(const char *id, ServerChoice *out) {
    char path[FSX_PATH], *text = read_choices(path);
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", id);
    for (char *line = text ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char *value = strchr(line, '=');
        if (!value || !belongs(line, id)) continue;
        *value++ = 0;
        const char *field = strchr(line, '.') + 1;
        if (!strcmp(field, "chosen")) out->chosen = !strcmp(value, "1");
        if (!strcmp(field, "address")) snprintf(out->address, sizeof out->address, "%s", value);
        if (!strcmp(field, "name")) snprintf(out->name, sizeof out->name, "%s", value);
    }
    free(text);
    if (address_ok(out->address)) return;
    out->address[0] = out->name[0] = 0;
    out->chosen = 0;
}

int srv_remember(const ServerChoice *c) {
    ServerChoice was;
    srv_choice(c->id, &was);
    if (was.chosen == c->chosen && !strcmp(was.address, c->address) && !strcmp(was.name, c->name)) return 1;
    char path[FSX_PATH], *old = read_choices(path), *text = malloc(CHOICES_MAX + sizeof *c + 200);
    if (!text) {
        free(old);
        return 0;
    }
    size_t n = (size_t)sprintf(text, "v=1\n");
    for (char *line = old ? strtok(old, "\n") : NULL; line; line = strtok(NULL, "\n"))
        if (strcmp(line, "v=1") && !belongs(line, c->id)) n += (size_t)sprintf(text + n, "%s\n", line);
    sprintf(text + n, "%s.chosen=%d\n%s.address=%s\n%s.name=%s\n", c->id, c->chosen, c->id, c->address, c->id, c->name);
    const int ok = path[0] && fsx_mkdirs(path) && fsx_state_write(path, text);
    free(text);
    free(old);
    return ok;
}

int srv_text(const ServerChoice *c, char *out, size_t cap) {
    return address_ok(c->address) && (size_t)snprintf(out, cap, "v=1\naddress=%s\nname=%s\n#end\n", c->address, c->name) < cap;
}
