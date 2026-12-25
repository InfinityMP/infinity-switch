// SPDX-License-Identifier: AGPL-3.0-or-later
// A made-up console on this PC, so that the whole app runs here: a folder is the SD card, the web is real, and a script presses
// the buttons. tools/app_preview.py builds and runs it.
//
//   sys_pc.exe <card folder> <assets> <font> <pictures folder> <script>
//   script: "A B X Y U D + - L R" press, "w" wait until nothing runs, "." one second, "," a moment, "=name" save a picture, "k:text" the next
//   keyboard's answer ("k:" alone gives up), "g:<title>" that game is open ("g:" none), "e:0" no emuMMC (before the start)
#include "app.h"
#include "plat_http.h"
#include "sys.h"
#include "ui.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *g_card, *g_script;
static char g_text[500], g_running[17], g_pictures[300];
static int g_emummc = 1, g_shown;
static const char *g_assets;

const char *sys_root(void) { return g_card; }
void sys_busy(int on) { (void)on; }
uint8_t *sys_font(size_t *n) { return (void)n, NULL; }

void sys_log(const char *format, ...) {
    va_list list;
    va_start(list, format);
    printf("log: ");
    vprintf(format, list);
    printf("\n");
    va_end(list);
}
unsigned sys_keys(int *quit) { return (void)quit, 0; }

int sys_distance(const char *host, int port) {   // made up, by the first part of the name: "ms24.kart.example" is 24 ms away
    int ms = -1;
    printf("distance: %s:%d\n", host, port);
    SDL_Delay(30);
    return sscanf(host, "ms%d.", &ms) == 1 ? ms : -1;
}

int sys_game_running(const char *title) { return !strcmp(title, g_running); }

void sys_info(SysInfo *out) { *out = (SysInfo){"23.5.0", "Atmosph\xC3\xA8re 1.12.3", 1, g_emummc}; }

int sys_games(SysGame *out, int max) {
    // Made-up games, so no real name or picture is in the project.
    static const char *const all[][3] = {{"0100ABCD00030000", "Quiet Garden", "1.2.0"}, {"0100ABCD00010000", "Star Kart Example", "4.0.1"},
                                         {"0100ABCD00020000", "Dungeon Example with a very long name that has to be cut somewhere", "2.7.7"},
                                         {"0100ABCD00040000", "Puzzle \xC3\x89toile", "1.0.0"}, {"0100ABCD00050000", "Old Racer", "3.0.0"},
                                         {"0100ABCD00060000", "\xE6\x97\xA5\xE6\x9C\xAC Quest", "1.0.1"}};
    int n = 0;
    for (; n < 6 && n < max; n++) {
        memset(&out[n], 0, sizeof out[n]);
        snprintf(out[n].title, sizeof out[n].title, "%s", all[n][0]);
        snprintf(out[n].name, sizeof out[n].name, "%s", all[n][1]);
        snprintf(out[n].version, sizeof out[n].version, "%s", all[n][2]);
        char icon[400];   // the app's own, as a stand-in
        snprintf(icon, sizeof icon, "%s/../icon.jpg", g_assets);
        if (n % 2) out[n].icon = SDL_LoadFile(icon, &out[n].icon_size);
    }
    return n;
}

int sys_keyboard(const char *title, const char *initial, char *out, size_t cap) {
    printf("keyboard: %s [%s] -> %s\n", title, initial, g_text[0] ? g_text : "(given up)");
    if (!g_text[0]) return 0;
    snprintf(out, cap, "%s", g_text);
    g_text[0] = 0;
    return 1;
}

int sys_download(const char *url, const char *path, int64_t max, void (*progress)(int64_t, void *), void *user, char *why, size_t cap) {
    char *data = malloc((size_t)max + 2);
    PlatHttpResult r = plat_http("GET", url, NULL, NULL, data, (size_t)max + 2, 15000);
    printf("download: %s -> %d, %d bytes\n", url, r.status, (int)r.length);
    int ok = r.status == 200 && r.length <= (size_t)max;
    if (ok) {
        FILE *f = fopen(path, "wb");
        ok = f && fwrite(data, 1, r.length, f) == r.length;
        if (f) fclose(f);
        if (progress) progress((int64_t)r.length, user);
    } else {
        snprintf(why, cap, r.status ? "The website answered with an error (%d)." : "The website can't be reached.", r.status);
    }
    free(data);
    return ok;
}

static void save(SDL_Renderer *r, const char *name) {
    char path[400];
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, UI_WIDTH, UI_HEIGHT, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_RenderReadPixels(r, NULL, s->format->format, s->pixels, s->pitch);
    snprintf(path, sizeof path, "%s/%02d-%s.bmp", g_pictures, ++g_shown, name);
    SDL_SaveBMP(s, path);
    SDL_FreeSurface(s);
}

int main(int argc, char **argv) {
    if (argc != 6) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    g_card = argv[1];
    g_assets = argv[2];
    snprintf(g_pictures, sizeof g_pictures, "%s", argv[4]);
    g_script = argv[5];
    if (strstr(g_script, "e:0")) g_emummc = 0;
    size_t n = 0;
    void *font = SDL_LoadFile(argv[3], &n);
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
    if (SDL_Init(SDL_INIT_VIDEO)) return 3;
    // No window: the picture is drawn into memory only, so nothing shows up on the owner's screen.
    SDL_Surface *screen = SDL_CreateRGBSurfaceWithFormat(0, UI_WIDTH, UI_HEIGHT, 32, SDL_PIXELFORMAT_ARGB8888);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(screen);
    if (!r || !ui_init(r, font, n, argv[2]) || !app_start()) {
        printf("start failed: %s\n", SDL_GetError());
        return 4;
    }
    uint32_t ms = 0;
    int on = 1;
    char script[2000];
    snprintf(script, sizeof script, "%s", g_script);
    for (char *word = strtok(script, " "); word && on; word = strtok(NULL, " ")) {
        static const char keys[] = "ABXYUD+-LR";
        const char *key = word[1] ? NULL : strchr(keys, *word);
        int frames = 1;
        unsigned press = key ? 1u << (key - keys) : 0;
        if (!strcmp(word, ".")) frames = 60;
        if (!strcmp(word, ",")) frames = 12;
        if (!strncmp(word, "k:", 2)) snprintf(g_text, sizeof g_text, "%s", word + 2);
        if (!strncmp(word, "g:", 2)) snprintf(g_running, sizeof g_running, "%s", word + 2);
        for (int i = 0; on && (i < frames || (!strcmp(word, "w") && !app_idle())); i++) {
            on = app_frame(press, ms += 16);
            press = 0;
            SDL_Delay(4);
        }
        if (*word == '=') {
            for (int i = 0; i < 40; i++) app_frame(0, ms += 16);   // the list glides into place
            save(r, word + 1);
        }
    }
    printf("left the app: %s\n", on ? "no" : "yes");
    app_stop();
    ui_end();
    SDL_Quit();
    return 0;
}
