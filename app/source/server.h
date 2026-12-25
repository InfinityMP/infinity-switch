// SPDX-License-Identifier: AGPL-3.0-or-later
// The servers of a game, as Infinity's directory (the Beholder) lists them, and which of them the player's game goes to. The directory
// is NPLN's own service: GET /v2/<id>/listings, the beholder project's docs/API.md.
//
// A patch that lets the player choose names its game there ("servers" in patch.json, docs/patches.md). The app writes the choice into
// romfs/infinity/server.txt of that game, and the patch reads it when the game starts.
#ifndef INF_SERVER_H
#define INF_SERVER_H

#include <stddef.h>

enum {
    SRV_ID = 25, SRV_ADDRESS = 256, SRV_NAME = 97,
    SRV_BYTES = 512 * 1024,   // the largest answer that is read
    SRV_MEASURED = 50,        // how many are asked for their distance, as in mod-core
    SRV_NOT = -1,             // the answer isn't a list of servers
    SRV_UNKNOWN = -1, SRV_SILENT = -2,   // in Server.ms
};

typedef struct {
    char address[SRV_ADDRESS];    // as the server announces it. A pass is for exactly this address
    char name[SRV_NAME], region[24];
    char identity[SRV_ADDRESS];   // whose accounts its players use. "": its own
    int players, capacity;
    int official;                 // run by the mod's makers: the directory knows it by the app's secret, which nobody else has
    int ms;                       // how far it is, there and back
    int unlisted;                 // the directory doesn't have it (srv_keep)
} Server;

typedef struct {
    char id[SRV_ID];              // the game in the directory
    int chosen;                   // 1: the player picked it. 0: srv_automatic
    char address[SRV_ADDRESS], name[SRV_NAME];   // "": none is known yet
} ServerChoice;

int srv_id_ok(const char *id);
// Reads the directory's answer. How many there are, and *out is malloc'd. An entry with something wrong in it is left out.
int srv_read(const char *text, Server **out);
int srv_find(const Server *list, int n, const char *address);   // -1: not there
// Puts the server in use first, so that it is measured whatever the length of the list. The directory may not have it (any more), or may not have
// answered (n is SRV_NOT): then it is added, with the accounts of `identity`. How many there are now.
int srv_keep(Server **list, int n, const ServerChoice *in_use, const char *identity);
// Whether a patch that plays as the player can use it: one that takes the accounts of `identity`. NULL: the patch needs no account.
int srv_usable(const Server *s, const char *identity);
// Official servers first, as on the PC, and of each kind the closest first. Behind those that answer the ones nobody asked, then the silent
// ones, one that isn't listed, and those that can't be used.
void srv_sort(Server *list, int n, const char *identity);
// Of a sorted list, the one for a player who picked none: the closest official one that answers, else the closest of the others. -1: none
int srv_automatic(const Server *list, int n, const char *identity);
void srv_place(const char *address, char *host, size_t cap, int *port);   // "https://a.example:8460": "a.example" and 8460

// What the card remembers, one for each game of the directory, whichever patch plays on it.
void srv_choice(const char *id, ServerChoice *out);   // the automatic one, not known yet, if nothing is remembered
int srv_remember(const ServerChoice *c);              // 1 when it is on the card
int srv_text(const ServerChoice *c, char *out, size_t cap);   // server.txt

#endif
