// SPDX-License-Identifier: AGPL-3.0-or-later
// What the app needs from the system under it: sys_nx.c on the console, tests/sys_pc.c on this PC.
#ifndef INF_SYS_H
#define INF_SYS_H

#include <stddef.h>
#include <stdint.h>

enum { SYS_GAMES = 128 };

typedef struct {
    char title[17], name[128], version[17];
    uint8_t *icon;           // JPEG, malloc'd, NULL when there is none
    size_t icon_size;
} SysGame;

typedef struct {
    char firmware[24], atmosphere[24];
    int is_atmosphere, emummc;   // emummc: the app runs on an emuMMC, not on the console's own system
} SysInfo;

typedef enum {
    KEY_A = 1, KEY_B = 2, KEY_X = 4, KEY_Y = 8, KEY_UP = 16, KEY_DOWN = 32, KEY_PLUS = 64, KEY_MINUS = 128, KEY_L = 256, KEY_R = 512,
} SysKey;

const char *sys_root(void);                          // the SD card
void sys_info(SysInfo *out);
int sys_games(SysGame *out, int max);                // the games on this system, -1 on failure
int sys_game_running(const char *title);
void sys_busy(int on);                               // while on, the console doesn't close the app
// The system's keyboard. 1 with a text, 0 when the player gave up. Only on the thread that draws.
int sys_keyboard(const char *title, const char *initial, char *out, size_t cap);
unsigned sys_keys(int *quit);                        // SysKey bits pressed since the last call
// A line in config/infinity/app.log, which starts anew with the app. Never a key, a code, a PIN or a link.
void sys_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
uint8_t *sys_font(size_t *n);                        // a TTF font, valid until the end
// How long a server takes to take a connection, in ms: the middle one of three. Nothing is sent. -1: it doesn't take one. It may be
// asked on several threads at once.
int sys_distance(const char *host, int port);

// Fetches url into path (at most max bytes). progress may be NULL. 1 when all of it came.
int sys_download(const char *url, const char *path, int64_t max, void (*progress)(int64_t got, void *user), void *user,
                 char *why, size_t cap);

#endif
