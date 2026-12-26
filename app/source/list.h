// SPDX-License-Identifier: AGPL-3.0-or-later
// Infinity's list of community patches: what developers offer for Switch games. Each entry is one exact file, so the list says what the
// file behind a link has to be. For now nobody at Infinity looks at them first; when somebody does, an entry has a seal (seal.h). The
// format is in the documentation of Infinity's Identity, "Crossplay with a console".
#ifndef INF_LIST_H
#define INF_LIST_H

#include "patch.h"

#include <stddef.h>
#include <stdint.h>

enum { LIST_BYTES = 4 * 1024 * 1024, LIST_PICTURE = 270 * 1024, LIST_NOT = -1, LIST_NEWER = -2 };

typedef struct {
    Patch patch;                     // what the zip must turn out to be. patch.app is the app's short name at Infinity
    char developer[64], about[640];  // about: a text for players, or why it was taken back
    char authors[160];               // who made it, when that isn't the developer alone. Only of a trusted developer, for nobody checks these names
    char picture[65];                // the SHA-256 of the app's picture, "" without one
    char link[LINK_SIZE];
    int64_t size;                    // of the zip
    int verified;                    // Infinity trusts the developer. For anybody else's patch the player is asked first (list_agreed)
    int gone;                        // 1: the file patch.hash is withdrawn for good. 2: all of this app is, for now
} ListItem;

// Reads the server's answer. How many there are, and *out is malloc'd. LIST_NOT when it isn't a list, LIST_NEWER when it is one for a
// newer app. An entry with something wrong or unknown in it is left out, above all one with a wrong seal, and the others stay.
// wanted: whether this game is on the console, NULL for all of them. Others are left out before their seal is looked at, which takes time.
int list_read(const char *text, int (*wanted)(const char *title), ListItem **out);

int list_find(const ListItem *list, int n, const char *app, const char *title);   // the one that can be used, or -1
int list_gone(const ListItem *list, int n, const Patch *p);                       // the entry that takes p back, or -1. Only its own app does, or any for one from a link
const char *list_differs(const ListItem *want, const Patch *is);                  // NULL, or what the zip has otherwise than the list says

// The highest version of each patch that was ever installed here. Withdrawals have no seal, so whoever has Infinity's server could take a
// version back and offer an older one with a hole in it: nothing below the highest is taken any more. An app's patches for two games have
// versions of their own, and the seal says which game one is for.
int list_reach(const Patch *p);               // this one is installed. 1 when the card knows it
int list_drop_older(ListItem *list, int n);   // how many entries are left

// Whether the player took this developer's patches of this app at their own risk. It is asked once for the two together.
int list_agreed(const char *app, const char *developer);
int list_agree(const char *app, const char *developer);   // 1 when the card knows it

int list_picture_ok(const void *data, size_t n);                                  // a PNG as the server makes them

#endif
