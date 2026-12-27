// SPDX-License-Identifier: AGPL-3.0-or-later
// A patch: one zip behind one link. docs/patches.md has the format.
//
//   patch.json   which game it is for, and what the player sees
//   patch.sig    optional: who made it. Once a signed patch is used, only its maker can update it
//   exefs/...    what goes to the game
//   romfs/...
#ifndef INF_PATCH_H
#define INF_PATCH_H

#include <stddef.h>

enum { LINK_SIZE = 400, PATCH_VERSIONS = 8, PATCH_MAX = 64 * 1024 * 1024 };

typedef struct {
    char title[17];          // the game's id: 16 digits, as in its folder's name
    char name[64], version[48];
    char versions[PATCH_VERSIONS][17];   // the game's versions it works with, as the console shows them
    int nversions;
    int login;               // it signs in as the player: see inst_give_login
    char signer[48];         // the Ed25519 key it is signed with, base64url. "": nobody signed it
    char hash[65];           // the zip's
    char app[64];            // the app on Infinity's list that it comes from (list.h). "": the player added it by its link
    char servers[25];        // the game in Infinity's directory whose servers the player can choose from (server.h). "": no choice
} Patch;

// What the player typed, as the link the app uses: "https://" may be left out. 0 when the app may not fetch from there: only
// https, or in a build for tests also http at a home network address.
int link_read(const char *typed, char out[LINK_SIZE]);
void link_host(const char *link, char *out, size_t cap);     // "example.com", for people to see whose it is
int link_owner(const char *link, char *out, size_t cap);     // whose repository on GitHub or Codeberg a release's file is in. 0 and "": the link doesn't say

int patch_read(const char *zip, Patch *out, char *why, size_t cap);
int patch_plain(const char *text);                           // something to show, without line breaks
int patch_fits(const Patch *p, const char *game_version);    // one that names no version fits all
void patch_versions(const Patch *p, char *out, size_t cap);  // "4.0.1, 4.0.2"
// The first 16 digits of the signer's SHA-256 in groups of four, for people to compare. 0 without a signer.
int patch_print(const Patch *p, char out[24]);

#endif
