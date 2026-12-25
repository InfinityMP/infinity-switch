// SPDX-License-Identifier: AGPL-3.0-or-later
// Puts a game's patch on the SD card and takes it off again.
//
// A patch (patch.h) brings exefs/subsdk0 to subsdk9 and romfs/..., which go to atmosphere/contents/<the game's id>/ and nowhere
// else. Anything else in its zip has it refused, above all the game's own program and what says which of the console's services
// it may use (main.npdm). Only README.txt and LICENSE.txt at the top are left out instead.
//
// What was done is written down before it is done, in config/infinity/installed/<title id>.txt. If the power goes in the middle,
// inst_recover takes everything back: a patch is on the card whole or not at all. Removing deletes only files that are still
// what the app wrote, and puts back what the player had there before.
#ifndef INF_INSTALL_H
#define INF_INSTALL_H

#include "patch.h"

#include <stddef.h>

enum { INST_FILES = 48, INST_DIRS = 64, INST_NAME = 160 };

typedef struct {
    char path[INST_NAME];   // from the card's top, with '/'
    char hash[65];
} InstFile;

typedef struct {
    char state[12];         // "installing", "installed", "removing"
    Patch patch;
    char link[LINK_SIZE];   // where it came from, and where an update is looked for
    int nfiles, nolds, nbackups, ndirs;
    InstFile files[INST_FILES];     // ours
    InstFile olds[INST_FILES];      // ours, from the version being replaced
    InstFile backups[INST_FILES];   // the player's, kept in config/infinity/backup/<title id>/
    char dirs[INST_DIRS][INST_NAME];   // folders the app made
} InstRecord;

typedef enum {
    INST_OK,
    INST_CONFLICT,      // a file that isn't ours is in the way: why names it. Nothing was changed
    INST_STUCK,         // the same, but replacing isn't possible either: the patch must be removed first
    INST_BAD_PACKAGE,   // nothing was changed
    INST_DISK,          // the card refused: what was done is taken back
} InstResult;

void inst_set_root(const char *root);                    // "sdmc:", or a folder in the tests
int inst_path(char out[], size_t cap, const char *rel);  // root/rel
int inst_title_ok(const char *title);                    // 16 lower or upper case hex digits

int inst_load(const char *title, InstRecord *r);         // 1 there is one, 0 none, -1 unreadable
int inst_intact(const InstRecord *r);                    // its files are still what the app wrote
// replace: the player said that their own files may be moved to the backup folder.
InstResult inst_install(const Patch *p, const char *link, const char *zip, int replace, char *why, size_t cap);
// kept: files left alone because they changed since the app wrote them.
InstResult inst_remove(const char *title, int *kept, char *why, size_t cap);
// The login that a patch plays with, in romfs/infinity/login.txt, which only that game reads. Removing a patch takes it away too.
// inst_give_login: one patch's own. NULL takes it away. A patch from elsewhere never finds the one of the patch before it.
// inst_share_login: text goes to all patches that were added by a link and ask for one. own: the player's own key, which none of those
// keeps when text is NULL. With own NULL nobody is signed in, and every patch loses its login. 0 when the card refused somewhere.
int inst_share_login(const char *text, const char *own);
int inst_give_login(const char *title, const char *text);
int inst_login_is(const char *title, const char *name, const char *uid);   // it has one, for this player
// The server that a patch plays on (server.h), in romfs/infinity/server.txt. NULL takes the file away. It goes with the patch too.
int inst_give_server(const char *title, const char *text);
int inst_recover(void);                                  // at start: how many unfinished ones were taken back, -1 on failure

// The link of the patch that was removed last from a game, so that nobody has to type it twice.
int inst_old_link(const char *title, char out[LINK_SIZE]);
int inst_keep_link(const char *title, const char *link);

#endif
