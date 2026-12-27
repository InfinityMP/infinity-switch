// SPDX-License-Identifier: AGPL-3.0-or-later
// Apps that changed their short name. Infinity's Identity tells the old ones beside its keys ("gameAliases" in GET /identity/v1/keys), and the
// card keeps the last answer. What was installed, chosen or agreed to under an old name counts under the new one too.
#ifndef INF_NAMES_H
#define INF_NAMES_H

enum { NAMES_ID = 25, NAMES_BYTES = 64 * 1024 };

int names_id_ok(const char *id);                // a short name: 1 to 24 of a-z and 0-9, with single hyphens between them
// Only one thread may call these two, and with the lock that other threads hold to ask the last two.
int names_read(const char *answer);             // how many names the server's answer has, -1 when it isn't one: then those from before stay
void names_load(void);                          // what the card remembers
int names_keep(void);                           // 1 when the card knows them
const char *names_now(const char *id);          // the name an app has now: id itself, unless it is an old one
int names_same(const char *a, const char *b);   // whether both are the same app

#endif
