// SPDX-License-Identifier: AGPL-3.0-or-later
#include "names.h"

#include "fsx.h"
#include "install.h"
#include "online/nx_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RENAMED "config/infinity/renamed.txt"
enum { NAMES_MAX = 100, FILE_MAX = 8 * 1024 };

static struct { char old[NAMES_ID], now[NAMES_ID]; } names[NAMES_MAX];
static int count;

int names_id_ok(const char *id) {
    const size_t n = strlen(id);
    return n && n < NAMES_ID && strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-") == n && id[0] != '-' && id[n - 1] != '-' && !strstr(id, "--");
}

static void add(const char *old, const char *now) {
    if (count == NAMES_MAX || !names_id_ok(old) || !names_id_ok(now) || !strcmp(old, now) || names_now(old) != old) return;
    strcpy(names[count].old, old);
    strcpy(names[count++].now, now);
}

int names_read(const char *answer) {
    const char *top = nxj_value(answer), *all = nxj_get(top, "gameAliases");
    if (!nxj_is_object(top) || !nxj_end(top) || !nxj_is_array(nxj_get(top, "keys")) || (all && !nxj_is_object(all))) return -1;
    count = 0;
    // {"old": "now", ...}. It is well formed, as nxj_end saw above.
    for (const char *p = all ? nxj_value(all + 1) : "}"; *p != '}';) {
        char old[NAMES_ID], now[NAMES_ID];
        const char *v = nxj_value(nxj_value(nxj_end(p)) + 1);   // behind the colon
        if (nxj_str(p, old, sizeof old) && nxj_str(v, now, sizeof now)) add(old, now);
        p = nxj_value(nxj_end(v));
        if (*p == ',') p = nxj_value(p + 1);
    }
    return count;
}

void names_load(void) {
    char path[FSX_PATH], *text = inst_path(path, FSX_PATH, RENAMED) ? fsx_state_read(path, FILE_MAX) : NULL;
    count = 0;
    for (char *line = text ? strtok(text, "\n") : NULL; line; line = strtok(NULL, "\n")) {
        char *now = strchr(line, '=');
        if (!now) continue;
        *now++ = 0;
        if (strcmp(line, "v")) add(line, now);
    }
    free(text);
}

int names_keep(void) {
    char path[FSX_PATH], text[NAMES_MAX * 2 * NAMES_ID + 8] = "v=1\n";
    size_t n = strlen(text);
    if (!inst_path(path, FSX_PATH, RENAMED)) return 0;
    for (int i = 0; i < count; i++) n += (size_t)sprintf(text + n, "%s=%s\n", names[i].old, names[i].now);
    char *is = fsx_state_read(path, FILE_MAX);
    const int same = is ? !strcmp(is, text) : !count;
    free(is);
    return same || (fsx_mkdirs(path) && fsx_state_write(path, text));
}

const char *names_now(const char *id) {
    for (int i = 0; i < count; i++)
        if (!strcmp(names[i].old, id)) return names[i].now;
    return id;
}

int names_same(const char *a, const char *b) { return !strcmp(names_now(a), names_now(b)); }
