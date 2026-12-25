// SPDX-License-Identifier: AGPL-3.0-or-later
// Everything is placed on a screen of 1280 x 720 and drawn 1.5 times as large, which is sharp on a TV and on the console.
#include "ui.h"

#include "infinity/inf_qr.h"

#include <SDL_image.h>
#include <SDL_ttf.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCALE 1.5f
// The colours of Infinity's site.
enum {
    BG = 0x02031d, BG2 = 0x080a2b, SURFACE = 0x0e1138, SURFACE2 = 0x161a49, INK = 0xeef0ff, INK2 = 0xb4b9e2, INK3 = 0x7d83b4,
    CYAN = 0x2fe0ff, VIOLET = 0x8a6bff, MAGENTA = 0xff40b8, GOOD = 0x3ee08f, WARN = 0xffc53d, BAD = 0xff5d6c, WHITE = 0xffffff,
};
enum { LEFT, CENTER, RIGHT };
enum { SIZES = 6, TEXTS = 160, ICONS = 24 };
static const int kSize[SIZES] = {17, 20, 24, 30, 40, 56};
enum { SMALL, BODY, LARGE, HEAD, TITLE, HUGE_ };

typedef struct {
    char *text;
    int size, bold, wrap;
    uint32_t color, used;
    SDL_Texture *t;
    int w, h;
} Text;

static struct {
    SDL_Renderer *r;
    TTF_Font *font[SIZES];
    SDL_Texture *back, *logo, *disc[2];
    Text texts[TEXTS];
    struct { char key[65]; SDL_Texture *t; uint32_t used; } icons[ICONS];   // t: NULL when it can't be drawn
    uint32_t frame, ms;
    float scroll;
    char heading[160];
    char qr_text[300];
    uint8_t qr[INF_QR_MAX * INF_QR_MAX];
    int qr_size;
} U;

// ---- shapes
static uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8) {
        const float x = (float)(a >> shift & 255), y = (float)(b >> shift & 255);
        out |= (uint32_t)(x + (y - x) * t + 0.5f) << shift;
    }
    return out;
}

static uint32_t brand(float t) { return t < 0.5f ? mix(CYAN, VIOLET, t * 2) : mix(VIOLET, MAGENTA, t * 2 - 1); }

static SDL_Color color(uint32_t rgb, int alpha) {
    return (SDL_Color){(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, (uint8_t)alpha};
}

static SDL_Texture *make_disc(int size) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s) return NULL;
    const float c = (size - 1) / 2.0f, r = size / 2.0f - 1;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float a = r + 0.5f - sqrtf((x - c) * (x - c) + (y - c) * (y - c));
            a = a < 0 ? 0 : a > 1 ? 1 : a;
            uint8_t *p = (uint8_t *)s->pixels + y * s->pitch + x * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = (uint8_t)(a * 255 + 0.5f);
        }
    SDL_Texture *t = SDL_CreateTextureFromSurface(U.r, s);
    SDL_FreeSurface(s);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

// A box with round corners. gradient: Infinity's own from left to right, instead of rgb.
static void box(float x, float y, float w, float h, float r, uint32_t rgb, int alpha, int gradient) {
    x *= SCALE, y *= SCALE, w *= SCALE, h *= SCALE, r *= SCALE;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    const float xs[5] = {x, x + r, x + w / 2, x + w - r, x + w}, us[5] = {0, 0.5f, 0.5f, 0.5f, 1};
    const float ys[4] = {y, y + r, y + h - r, y + h}, vs[4] = {0, 0.5f, 0.5f, 1};
    SDL_Vertex v[20];
    int index[72], n = 0;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 5; i++) {
            SDL_Vertex *p = &v[j * 5 + i];
            p->position = (SDL_FPoint){xs[i], ys[j]};
            p->tex_coord = (SDL_FPoint){us[i], vs[j]};
            p->color = color(gradient ? brand((xs[i] - x) / w) : rgb, alpha);
        }
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 4; i++) {
            const int a = j * 5 + i, quad[6] = {a, a + 1, a + 5, a + 1, a + 6, a + 5};
            memcpy(index + n, quad, sizeof quad);
            n += 6;
        }
    SDL_RenderGeometry(U.r, U.disc[r > 20 * SCALE], v, 20, index, n);
}

static void outlined(float x, float y, float w, float h, float r, uint32_t fill, int alpha, uint32_t line, int gradient, float width) {
    box(x - width, y - width, w + 2 * width, h + 2 * width, r + width, line, 255, gradient);
    box(x, y, w, h, r, fill, alpha, 0);
}

static void picture(SDL_Texture *t, float x, float y, float w, float h, int alpha) {
    const SDL_FRect to = {x * SCALE, y * SCALE, w * SCALE, h * SCALE};
    if (!t) return;
    SDL_SetTextureAlphaMod(t, (uint8_t)alpha);
    SDL_RenderCopyF(U.r, t, NULL, &to);
}

// ---- text
static Text *render(const char *s, int size, int bold, uint32_t rgb, float wrap) {
    Text *old = &U.texts[0];
    for (int i = 0; i < TEXTS; i++) {
        Text *t = &U.texts[i];
        if (t->t && t->size == size && t->bold == bold && t->color == rgb && t->wrap == (int)wrap && !strcmp(t->text, s)) {
            t->used = U.frame;
            return t;
        }
        if (!t->t ? old->t != NULL : old->t && t->used < old->used) old = t;
    }
    if (old->t) SDL_DestroyTexture(old->t);
    free(old->text);
    memset(old, 0, sizeof *old);
    TTF_SetFontStyle(U.font[size], bold ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL);
    SDL_Surface *p = wrap > 0 ? TTF_RenderUTF8_Blended_Wrapped(U.font[size], s, color(rgb, 255), (uint32_t)(wrap * SCALE))
                              : TTF_RenderUTF8_Blended(U.font[size], s, color(rgb, 255));
    if (!p) return NULL;
    old->t = SDL_CreateTextureFromSurface(U.r, p);
    old->w = p->w, old->h = p->h;
    SDL_FreeSurface(p);
    old->text = strdup(s);
    if (!old->t || !old->text) return NULL;
    old->size = size, old->bold = bold, old->wrap = (int)wrap, old->color = rgb, old->used = U.frame;
    return old;
}

static float width(const char *s, int size, int bold) {
    int w = 0;
    TTF_SetFontStyle(U.font[size], bold ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL);
    TTF_SizeUTF8(U.font[size], s, &w, NULL);
    return w / SCALE;
}

// One line, cut with an ellipsis at max (0: no limit). x is its left end, middle or right end. The width it took.
static float line(float x, float y, const char *s, int size, int bold, uint32_t rgb, int align, float max) {
    char cut[320];
    if (!*s) return 0;
    snprintf(cut, sizeof cut, "%s", s);
    if (max > 0 && width(cut, size, bold) > max) {
        size_t n = strlen(cut);
        if (n > sizeof cut - 4) n = sizeof cut - 4;
        do {
            while (n && ((unsigned char)cut[--n] & 0xC0) == 0x80) {}   // whole characters only
            strcpy(cut + n, "\xE2\x80\xA6");
        } while (n && width(cut, size, bold) > max);
    }
    Text *t = render(cut, size, bold, rgb, 0);
    if (!t) return 0;
    const float w = t->w / SCALE;
    if (align == CENTER) x -= w / 2;
    if (align == RIGHT) x -= w;
    const SDL_FRect to = {floorf(x * SCALE), floorf(y * SCALE), (float)t->w, (float)t->h};
    SDL_RenderCopyF(U.r, t->t, NULL, &to);
    return w;
}

// Several lines, w wide. The height they took.
static float paragraph(float x, float y, float w, const char *s, int size, uint32_t rgb) {
    Text *t = *s ? render(s, size, 0, rgb, w) : NULL;
    if (!t) return 0;
    const SDL_FRect to = {floorf(x * SCALE), floorf(y * SCALE), (float)t->w, (float)t->h};
    SDL_RenderCopyF(U.r, t->t, NULL, &to);
    return t->h / SCALE;
}

// The same, cut after some lines.
static float few_lines(float x, float y, float w, const char *s, int lines) {
    Text *t = *s ? render(s, BODY, 0, INK2, w) : NULL;
    if (!t) return 0;
    const int most = lines * TTF_FontLineSkip(U.font[BODY]), h = t->h < most ? t->h : most;
    const SDL_Rect from = {0, 0, t->w, h};
    const SDL_FRect to = {floorf(x * SCALE), floorf(y * SCALE), (float)t->w, (float)h};
    SDL_RenderCopyF(U.r, t->t, &from, &to);
    return h / SCALE;
}

static uint32_t tone(UiTone t) { return t == TONE_GOOD ? GOOD : t == TONE_WARN ? WARN : t == TONE_BAD ? BAD : t == TONE_NEW ? CYAN : INK2; }

// ---- parts
enum { X0 = 170, X1 = 1110, W = X1 - X0 };

static float button(float x, float y, char key, const char *text) {
    const char name[2] = {key == '-' ? 0 : key, 0};
    box(x, y, 30, 30, key == 'R' ? 7 : 15, SURFACE2, 255, 0);   // the one on the console's shoulder isn't round
    if (key == '-') box(x + 9, y + 13.5f, 12, 3, 1, INK, 255, 0);
    else line(x + 15, y + 2, name, BODY, 1, INK, CENTER, 0);
    return 30 + 9 + line(x + 39, y + 1, text, BODY, 0, INK2, LEFT, 0);
}

static void footer(const UiView *v) {
    float total = 0;
    for (int i = 0; i < v->nhints; i++) total += 39 + width(v->hints[i].text, BODY, 0) + (i ? 34 : 0);
    float x = X1 - 18 - total;
    if (v->nhints) box(x - 18, 652, total + 36, 48, 24, BG2, 235, 0);   // the background is bright down here
    for (int i = 0; i < v->nhints; i++) x += button(x, 661, v->hints[i].key, v->hints[i].text) + 34;
}

static void header(const UiView *v) {
    picture(U.logo, X0, 26, 60, 60, 255);
    line(X0 + 76, 31, "Infinity", HEAD, 1, INK, LEFT, 0);
    line(X0 + 77, 65, v->system, SMALL, 0, INK3, LEFT, 600);
    if (!v->account[0]) return;
    const float w = width(v->account, BODY, 1);
    const float shown = w > 260 ? 260 : w;
    box(X1 - shown - 62, 36, shown + 62, 42, 21, SURFACE, 235, 0);
    box(X1 - shown - 46, 51, 12, 12, 6, GOOD, 255, 0);
    line(X1 - 22, 44, v->account, BODY, 1, INK, RIGHT, 260);
}

static void progress(float x, float y, float w, int percent) {
    box(x, y, w, 6, 3, SURFACE2, 255, 0);
    if (percent >= 0) {
        if (percent) box(x, y, w * (percent > 100 ? 100 : percent) / 100, 6, 3, 0, 255, 1);
        return;
    }
    const float t = (U.ms % 1600) / 1600.0f, at = (w - 120) * (0.5f - 0.5f * cosf(t * 6.2832f));
    box(x + at, y, 120, 6, 3, 0, 255, 1);
}

static void draw_busy(const UiView *v) {
    const float glow = 0.5f + 0.5f * sinf(U.ms / 700.0f);
    picture(U.logo, 640 - 100, 190, 200, 200, 215 + (int)(40 * glow));
    line(640, 420, v->busy, LARGE, 0, INK, CENTER, 860);
    progress(640 - 180, 476, 360, v->percent);
}

static void draw_welcome(const UiView *v) {
    outlined(X0, 116, W, 516, 24, BG2, 238, SURFACE2, 0, 1);
    picture(U.logo, 640 - 95, 150, 190, 190, 255);
    line(640, 362, "Play your games on Infinity", TITLE, 1, INK, CENTER, 0);
    line(640, 422, "Sign in with Discord, then add the patches for your games.", BODY, 0, INK2, CENTER, 0);
    box(640 - 160, 480, 320, 58, 29, 0, 255, 1);
    line(640, 491, "Press A to sign in", LARGE, 1, WHITE, CENTER, 0);
    line(640, 566, v->notice, BODY, 0, tone(v->notice_tone), CENTER, W - 80);
}

static void draw_code(const UiView *v) {
    outlined(X0, 116, W, 516, 24, BG2, 238, SURFACE2, 0, 1);
    static const char *const steps[] = {"Scan the code with your phone's camera", "Sign in with Discord", "Check that this code matches"};
    line(X0 + 44, 150, "Sign in", TITLE, 1, INK, LEFT, 0);
    for (int i = 0; i < 3; i++) {
        const float y = 226 + 50.0f * i;
        const char number[2] = {(char)('1' + i), 0};
        box(X0 + 44, y, 32, 32, 16, SURFACE2, 255, 0);
        line(X0 + 60, y + 3, number, BODY, 1, CYAN, CENTER, 0);
        line(X0 + 92, y + 3, steps[i], BODY, 0, INK, LEFT, 420);
    }
    outlined(X0 + 44, 392, 430, 92, 18, SURFACE, 255, 0, 1, 2);
    line(X0 + 44 + 215, 402, v->code, HUGE_, 1, INK, CENTER, 410);
    char text[120];
    if (v->confirming) {
        line(X0 + 44, 512, "Almost there. Confirm on your phone.", BODY, 1, GOOD, LEFT, 430);
    } else {
        snprintf(text, sizeof text, "Waiting for your phone. Good for %d:%02d.", v->seconds / 60, v->seconds % 60);
        line(X0 + 44, 512, text, BODY, 0, INK2, LEFT, 460);
    }
    progress(X0 + 44, 556, 430, -1);

    if (strcmp(U.qr_text, v->url)) {
        snprintf(U.qr_text, sizeof U.qr_text, "%s", v->url);
        U.qr_size = inf_qr(v->url, U.qr);
    }
    const float side = 400, x = X1 - 44 - side, y = 174;
    box(x, y, side, side, 22, WHITE, 255, 0);
    if (!U.qr_size) return;
    // Whole pixels, or a camera sees thin lines between the squares. Four squares of white around it, as the standard asks.
    const int cell = (int)(side * SCALE) / (U.qr_size + 8), all = cell * U.qr_size;
    const int left = (int)((x + side / 2) * SCALE) - all / 2, top = (int)((y + side / 2) * SCALE) - all / 2;
    SDL_SetRenderDrawColor(U.r, 2, 3, 29, 255);
    for (int j = 0; j < U.qr_size; j++)
        for (int i = 0; i < U.qr_size; i++)
            if (U.qr[j * U.qr_size + i]) SDL_RenderFillRect(U.r, &(SDL_Rect){left + i * cell, top + j * cell, cell, cell});
}

static SDL_Texture *icon(const UiGame *g) {
    int old = 0;
    if (!g->icon) return NULL;
    for (int i = 0; i < ICONS; i++) {
        if (U.icons[i].used && !strcmp(U.icons[i].key, g->key)) {
            U.icons[i].used = U.frame;
            return U.icons[i].t;
        }
        if (U.icons[i].used < U.icons[old].used) old = i;
    }
    // Of the web's pictures only PNG is read: the library's WebP reader is an old one with a known hole.
    SDL_RWops *data = SDL_RWFromConstMem(g->icon, (int)g->icon_size);
    SDL_Surface *s = g->png ? IMG_LoadPNG_RW(data) : IMG_Load_RW(data, 0);
    SDL_RWclose(data);
    if (U.icons[old].t) SDL_DestroyTexture(U.icons[old].t);
    U.icons[old].t = s ? SDL_CreateTextureFromSurface(U.r, s) : NULL;
    U.icons[old].used = U.frame;
    snprintf(U.icons[old].key, sizeof U.icons[old].key, "%s", g->key);
    SDL_FreeSurface(s);
    return U.icons[old].t;
}

enum { CARD = 108, STEP = 122, TOP = 172, SHOWN = 4 };

static float pill(float right, float y, const UiGame *g) {   // the width it took
    if (!g->pill[0]) return 0;
    const float w = width(g->pill, SMALL, 1) + 34;
    const uint32_t c = g->dim ? INK3 : tone(g->tone);
    box(right - w, y, w, 34, 17, mix(BG2, c, 0.18f), 255, 0);
    line(right - w / 2, y + 5, g->pill, SMALL, 1, c, CENTER, 0);
    return w;
}

// The picture of a game or patch, or how good the line to a server is.
static void face(const UiGame *g, float x, float y, float side) {
    SDL_Texture *t = icon(g);
    if (t) {
        picture(t, x, y, side, side, g->dim ? 110 : 255);
        return;
    }
    box(x, y, side, side, 12, SURFACE2, 255, 0);
    if (!g->signal) return;
    const uint32_t c = g->dim ? INK3 : g->signal > 3 ? GOOD : g->signal > 1 ? WARN : BAD;
    const float w = side / 9, left = x + (side - w * (UI_BARS * 2 - 1)) / 2, foot = y + side * 0.76f;
    for (int i = 0; i < UI_BARS; i++) {
        const float h = side * (0.16f + 0.12f * i);
        box(left + 2 * w * i, foot - h, w, h, 3, i + 1 < g->signal ? c : mix(SURFACE2, INK3, 0.35f), 255, 0);
    }
}

static void draw_games(const UiView *v) {
    const float head = line(X0, 112, v->heading, HEAD, 1, INK, LEFT, v->notice[0] ? W * 0.6f : W);
    line(X1, 121, v->notice, BODY, 0, tone(v->notice_tone), RIGHT, W - 50 - head);
    if (!v->ngames) {
        outlined(X0, TOP, W, 200, 20, BG2, 238, SURFACE2, 0, 1);
        line(640, TOP + 82, v->empty, LARGE, 0, INK2, CENTER, 0);
        return;
    }
    // The selected card stays in view, and the list glides there.
    float want = v->selected > SHOWN - 2 ? (float)(v->selected - (SHOWN - 2)) : 0;
    const float last = v->ngames > SHOWN ? (float)(v->ngames - SHOWN) : 0;
    if (want > last) want = last;
    if (strcmp(U.heading, v->heading)) U.scroll = want;   // another list
    snprintf(U.heading, sizeof U.heading, "%s", v->heading);
    U.scroll += (want - U.scroll) * 0.25f;
    if (fabsf(want - U.scroll) < 0.01f) U.scroll = want;
    SDL_RenderSetClipRect(U.r, &(SDL_Rect){0, (int)((TOP - 8) * SCALE), UI_WIDTH, (int)((STEP * SHOWN + 2) * SCALE)});
    for (int i = 0; i < v->ngames; i++) {
        const UiGame *g = &v->games[i];
        const float y = TOP + STEP * (i - U.scroll);
        if (y < TOP - STEP || y > TOP + STEP * SHOWN) continue;
        const int on = i == v->selected, back = g->dim ? 205 : 245;
        outlined(X0 + 3, y, W - 6, CARD, 18, on ? SURFACE : BG2, on ? 255 : back, SURFACE2, on, on ? 3 : 1);
        face(g, X0 + 15, y + 12, 84);
        const float room = W - 6 - 118 - 40 - pill(X1 - 22, y + 36, g), top = g->server[0] ? y + 10 : y + 22;
        line(X0 + 118, top, g->name, LARGE, 1, g->dim ? INK3 : INK, LEFT, room);
        line(X0 + 118, top + (g->server[0] ? 35 : 38), g->detail, SMALL, 0, g->dim ? INK3 : INK2, LEFT, room);
        line(X0 + 118, top + 60, g->server, SMALL, 0, tone(g->server_tone), LEFT, room);
    }
    SDL_RenderSetClipRect(U.r, NULL);
    if (v->ngames > SHOWN) {
        const float all = STEP * SHOWN - 14, part = all * SHOWN / v->ngames;
        box(X1 + 14, TOP, 4, all, 2, SURFACE2, 255, 0);
        box(X1 + 14, TOP + (all - part) * (last > 0 ? U.scroll / last : 0), 4, part, 2, VIOLET, 255, 0);
    }
}

static void draw_game(const UiView *v) {
    const UiGame *g = &v->games[v->selected];
    outlined(X0, 116, W, 516, 24, BG2, 238, SURFACE2, 0, 1);
    face(g, X0 + 44, 146, 96);
    const float room = W - 164 - 64 - pill(X1 - 44, 177, g);
    line(X0 + 164, 158, g->name, HEAD, 1, INK, LEFT, room);
    line(X0 + 164, 202, v->page_version, BODY, 0, INK2, LEFT, room);
    // A text above rows gets four lines at most.
    const float text = few_lines(X0 + 44, v->nrows ? 262 : 276, W - 88, v->text, v->nrows ? 4 : 12), first = v->nrows && text > 0 ? 262 + text + 14 : 262;
    const float h = v->nrows > 6 ? 39 : text > 0 ? 41 : 45;
    for (int i = 0; i < v->nrows; i++) {
        const float y = first + (h + (v->nrows > 6 ? 5 : 6)) * i;
        box(X0 + 44, y, W - 88, h, 12, SURFACE, 255, 0);
        line(X0 + 64, y + h / 2 - 13, v->rows[i].name, BODY, 0, INK3, LEFT, 0);
        line(X0 + 180, y + h / 2 - (v->rows[i].small ? 11 : 13), v->rows[i].value, v->rows[i].small ? SMALL : BODY, i == 0, INK, LEFT, W - 88 - 160);
    }
    line(X0 + 44, 576, v->notice, BODY, 1, tone(v->notice_tone), LEFT, W - 88);
}

static void draw_question(const UiView *v) {
    SDL_SetRenderDrawBlendMode(U.r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(U.r, 2, 3, 29, 200);
    SDL_RenderFillRect(U.r, NULL);
    const float w = 720, x = 640 - w / 2;
    Text *t = render(v->ask_text, BODY, 0, INK2, w - 88);
    const float body = t ? t->h / SCALE : 0, h = 40 + 44 + body + 34 + 46 + 34, y = 360 - h / 2;
    outlined(x, y, w, h, 24, SURFACE, 255, 0, 1, 2);
    line(x + 44, y + 34, v->ask_title, HEAD, 1, INK, LEFT, w - 88);
    paragraph(x + 44, y + 86, w - 88, v->ask_text, BODY, INK2);
    const float at = y + h - 34 - 34, yes = 39 + width(v->ask_yes, BODY, 0), no = 39 + width(v->ask_no, BODY, 0);
    if (v->ask_no[0]) button(x + w - 44 - yes - 34 - no, at, 'B', v->ask_no);
    button(x + w - 44 - yes, at, 'A', v->ask_yes);
}

void ui_draw(const UiView *v, uint32_t ms) {
    U.frame++;
    U.ms = ms;
    SDL_SetRenderDrawColor(U.r, 2, 3, 29, 255);
    SDL_RenderClear(U.r);
    picture(U.back, 0, 0, 1280, 720, 255);
    if (v->screen == UI_BUSY) draw_busy(v);
    else header(v);
    if (v->screen == UI_WELCOME) draw_welcome(v);
    if (v->screen == UI_CODE) draw_code(v);
    if (v->screen == UI_GAMES) draw_games(v);
    if (v->screen == UI_GAME) draw_game(v);
    if (v->screen != UI_BUSY && v->busy[0]) {
        const float w = width(v->busy, BODY, 0) > 520 ? 520 : width(v->busy, BODY, 0);
        box(X0, 646, (w > 260 ? w : 260) + 44, 60, 20, BG2, 240, 0);
        line(X0 + 22, 653, v->busy, BODY, 0, INK, LEFT, 520);
        progress(X0 + 22, 688, w > 260 ? w : 260, v->percent);
    }
    if (v->screen != UI_BUSY && !v->asking) footer(v);
    if (v->asking) draw_question(v);
    SDL_RenderPresent(U.r);
}

int ui_init(SDL_Renderer *r, const void *font, size_t font_size, const char *assets) {
    char path[300];
    memset(&U, 0, sizeof U);
    U.r = r;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    if (TTF_Init() || !font) return 0;
    for (int i = 0; i < SIZES; i++)
        if (!(U.font[i] = TTF_OpenFontRW(SDL_RWFromConstMem(font, (int)font_size), 1, (int)(kSize[i] * SCALE)))) return 0;
    snprintf(path, sizeof path, "%s/background.jpg", assets);
    U.back = IMG_LoadTexture(r, path);
    snprintf(path, sizeof path, "%s/logo.png", assets);
    U.logo = IMG_LoadTexture(r, path);
    U.disc[0] = make_disc(48);
    U.disc[1] = make_disc(96);
    return U.back && U.logo && U.disc[0] && U.disc[1];
}

void ui_end(void) {
    for (int i = 0; i < TEXTS; i++) {
        if (U.texts[i].t) SDL_DestroyTexture(U.texts[i].t);
        free(U.texts[i].text);
    }
    for (int i = 0; i < ICONS; i++)
        if (U.icons[i].t) SDL_DestroyTexture(U.icons[i].t);
    for (int i = 0; i < SIZES; i++)
        if (U.font[i]) TTF_CloseFont(U.font[i]);
    TTF_Quit();
}
