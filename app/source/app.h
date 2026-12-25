// SPDX-License-Identifier: AGPL-3.0-or-later
// What the app does, on any system: sign in, find the games, put their patches on the card, take them off again.
// Work runs on a thread of its own; app_frame draws and answers the buttons.
#ifndef INF_APP_H
#define INF_APP_H

#include <stdint.h>

int app_start(void);                            // after ui_init
int app_frame(unsigned keys, uint32_t ms);      // SysKey bits; 0 when the player leaves the app
int app_idle(void);                             // nothing is running (tests)
void app_stop(void);                            // waits for what runs

#endif
