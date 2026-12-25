// SPDX-License-Identifier: AGPL-3.0-or-later
// The app's screens. ui_draw shows a UiView and knows nothing else, so the same screens can be looked at on a PC.
#ifndef INF_UI_H
#define INF_UI_H

#include <SDL.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { TONE_PLAIN, TONE_GOOD, TONE_WARN, TONE_BAD, TONE_NEW } UiTone;
typedef enum { UI_BUSY, UI_WELCOME, UI_CODE, UI_GAMES, UI_GAME } UiScreen;
enum { UI_ROWS = 7, UI_BARS = 4 };

typedef struct {
    char key[65], name[128], detail[240], pill[32];   // key: what its picture is known by
    UiTone tone;
    char server[160];              // a third line: where the game plays
    UiTone server_tone;
    int signal;                    // a server: how good its line is, from 1 (no answer) to 1 + UI_BARS, in place of a picture
    int dim;                       // a game without a patch
    const uint8_t *icon;           // the console's own, or with `png` one from the web
    size_t icon_size;
    int png;
} UiGame;

typedef struct {
    UiScreen screen;
    char account[64];              // "" when signed out
    char system[96];
    char notice[240];              // a line under the title
    UiTone notice_tone;
    // UI_BUSY, and a bar at the bottom of the other screens while something runs
    char busy[160];
    int percent;                   // -1: unknown
    // UI_CODE
    char code[20], url[300];
    int seconds, confirming;
    // UI_GAMES, and UI_GAME: the page of the selected one. Patches and servers are shown the same way as games
    char heading[160], empty[120];
    const UiGame *games;
    int ngames, selected;
    // UI_GAME: a text, rows, or both
    char page_version[120], text[700];
    struct { char name[20], value[420]; int small; } rows[UI_ROWS];
    int nrows;
    // a question over everything
    int asking;
    char ask_title[120], ask_text[1100], ask_yes[40], ask_no[40];
    struct { char key; char text[40]; } hints[6];   // key: 'A', 'B', 'X', 'Y', '+', '-', 'R'
    int nhints;
} UiView;

enum { UI_WIDTH = 1920, UI_HEIGHT = 1080 };

int ui_init(SDL_Renderer *r, const void *font, size_t font_size, const char *assets);
void ui_draw(const UiView *v, uint32_t ms);   // ms: a clock, for what moves
void ui_end(void);

#endif
