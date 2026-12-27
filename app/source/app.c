// SPDX-License-Identifier: AGPL-3.0-or-later
#include "app.h"

#include "account.h"
#include "fsx.h"
#include "install.h"
#include "list.h"
#include "names.h"
#include "patch.h"
#include "plat_http.h"
#include "server.h"
#include "sys.h"
#include "ui.h"
#include "updater/upd_semver.h"

#include <SDL.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef enum { PHASE_START, PHASE_OUT, PHASE_SIGNING, PHASE_IN } Phase;
typedef enum { JOB_NONE, JOB_START, JOB_SIGN_IN, JOB_SIGN_OUT, JOB_LOOK, JOB_LIST, JOB_TURN_ON, JOB_AGREED, JOB_ADD, JOB_UPDATE, JOB_INSTALL, JOB_REPLACE, JOB_REMOVE, JOB_SERVERS, JOB_PICK } Job;
typedef enum { ON_GAMES, ON_GAME, ON_LIST, ON_ITEM, ON_SERVERS } Place;   // the games; of one game: the page of the patch it uses, its patches, one that it doesn't use, its servers
typedef enum { LIST_NONE, LIST_FRESH, LIST_OLD, LIST_TOO_NEW } ListState;
typedef enum { ASK_NONE, ASK_TELL, ASK_COMMUNITY, ASK_USE, ASK_REPLACE, ASK_REMOVE, ASK_SIGN_OUT } Ask;
typedef enum { GAME_NONE, GAME_READY, GAME_VERSION, GAME_CHANGED, GAME_UNREADABLE } GameState;

typedef struct {
    GameState state;
    Patch patch;            // the one on the card
    char link[LINK_SIZE];
    int item, gone;         // in A.items, or -1: what the list has from the same app, and what takes the patch back
    int newer;              // the item isn't the one on the card, and is for this version of the game
    int offers, more;       // how many patches the list has for the game. more: those for its version that it doesn't use
    ServerChoice server;    // where the patch plays, when it lets the player choose
    int server_ms;          // Server.ms of that one
    char no_key[200];       // why a patch by link plays without the player's account. "": it doesn't, or nobody knows yet
} Status;

typedef struct {
    uint8_t *data;
    size_t size;
    int tried;
} Picture;

// A patch that was fetched and waits, as config/infinity/tmp/patch.zip, for the player's yes.
typedef struct {
    Patch patch;
    char link[LINK_SIZE], in_the_way[INST_NAME];
    int game, update;       // update: from where the game's patch came from
    char by[64];            // from Infinity's list: the developer
} Found;

// What the player is told about every patch that isn't by somebody whom Infinity trusts.
#define AT_OWN_RISK "We don't check it, and we take no responsibility for what it contains or does. If you install it, you do so at your own risk."

enum { USED = -1 };   // in a view: the patch that the game uses, when the list doesn't have it

static struct {
    SDL_mutex *lock;
    SDL_cond *wake;
    SDL_Thread *thread;
    // below: only with the lock
    Job job;
    int at, stop, working;          // at: the game the job is about
    char typed[LINK_SIZE];          // the last link that was typed, until its patch is in place
    Phase phase;
    Place place;
    char busy[160];
    int percent;
    char notice[240];
    UiTone tone;
    int news;                       // the notice says what just happened, so a game's page shows it too
    int no_login;                   // the games couldn't be signed in
    Account account;
    SignState sign;
    int cancel, choosing, chosen;   // choosing: 1 asked, 2 on screen. chosen: 1 a name, -1 given up
    char name[64];
    Found found;
    SysInfo info;
    Status status[SYS_GAMES];
    int order[SYS_GAMES];
    ListItem *items;                // Infinity's list. Only the worker changes it
    Picture *pictures;              // one for each item
    int nitems, *view, nview, picked;   // view: the patches of the selected game, as places in items or USED
    ListState list;
    uint32_t list_ms;
    char app[64], app_title[17];    // what JOB_TURN_ON and JOB_AGREED are about
    char maker[64];                 // whose patch ASK_COMMUNITY is about
    Server *servers;                // of the game servers_id in the directory. Only the worker changes them
    int nservers, servers_fresh, no_directory, no_server;   // fresh: the directory answered. no_directory: nobody is there, so the other games don't wait for it too.
                                    // no_server: a game has none yet
    uint32_t servers_ms;
    char servers_id[SRV_ID], pick[SRV_ADDRESS];   // pick: what JOB_PICK is about, "" for the automatic one
    int server_at;                  // the row on ON_SERVERS: 0 is "Automatic". -1: the one in use, once the servers are there
    Place back;                     // from ON_SERVERS
    // the worker fills these once, before PHASE_START ends
    SysGame *games;
    int ngames;
    int selected;
    Ask ask;
    int asked;                      // the game that a question is about
    char ask_title[120], ask_text[700];
    UiGame *cards, *offers;         // the drawing thread's own. offers: patches or servers
    int noffers;
} A;

#define LOCK SDL_LockMutex(A.lock)
#define UNLOCK SDL_UnlockMutex(A.lock)

static void busy(int percent, const char *format, ...) {
    va_list list;
    LOCK;
    va_start(list, format);
    vsnprintf(A.busy, sizeof A.busy, format, list);
    va_end(list);
    A.percent = percent;
    UNLOCK;
}

static void note(UiTone tone, const char *text) {
    LOCK;
    snprintf(A.notice, sizeof A.notice, "%s", text);
    A.tone = tone;
    A.news = 0;
    UNLOCK;
}

static void announce(const char *title, const char *format, ...) {
    va_list list;
    LOCK;
    A.ask = ASK_TELL;
    snprintf(A.ask_title, sizeof A.ask_title, "%s", title);
    va_start(list, format);
    vsnprintf(A.ask_text, sizeof A.ask_text, format, list);
    va_end(list);
    UNLOCK;
}

static int card(char out[FSX_PATH], const char *rel) { return inst_path(out, FSX_PATH, rel); }

static int waiting_zip(char out[FSX_PATH]) { return card(out, "config/infinity/tmp/patch.zip"); }

static void drop_zip(void) {
    char path[FSX_PATH];
    if (waiting_zip(path)) fsx_remove(path);
}

static int game_of(const char *title) {
    for (int i = 0; i < A.ngames; i++)
        if (!strcmp(A.games[i].title, title)) return i;
    return -1;
}
static int here(const char *title) { return game_of(title) >= 0; }

// What Infinity's list says about the patch of a game. With the lock.
static void match(int i) {
    Status *s = &A.status[i];
    const int has = s->state != GAME_NONE && s->state != GAME_UNREADABLE;
    s->item = has && s->patch.app[0] ? list_find(A.items, A.nitems, s->patch.app, s->patch.title) : -1;
    s->gone = has ? list_gone(A.items, A.nitems, &s->patch) : -1;
    s->newer = s->item >= 0 && strcmp(A.items[s->item].patch.hash, s->patch.hash) && patch_fits(&A.items[s->item].patch, A.games[i].version);
    s->offers = s->more = 0;
    if (s->item >= 0) memcpy(s->patch.name, A.items[s->item].patch.name, sizeof s->patch.name);   // an app may change its name, and its patch has the old one inside
    for (int k = 0; k < A.nitems; k++) {
        const int ours = !A.items[k].gone && !strcmp(A.items[k].patch.title, A.games[i].title);
        s->offers += ours;
        s->more += ours && k != s->item && patch_fits(&A.items[k].patch, A.games[i].version);
    }
}

// ---- what is on the card. Nothing is asked on the web for this.
static void look_at(int i) {
    const SysGame *g = &A.games[i];
    InstRecord *r = malloc(sizeof *r);
    const int have = r ? inst_load(g->title, r) : -1;
    GameState state = GAME_NONE;
    if (have < 0) state = GAME_UNREADABLE;
    if (have > 0) state = strcmp(r->state, "installed") || !inst_intact(r) ? GAME_CHANGED : patch_fits(&r->patch, g->version) ? GAME_READY : GAME_VERSION;
    if (have > 0 && r->patch.app[0] && !strcmp(r->state, "installed") && !list_reach(&r->patch)) sys_log("list: the version of %s isn't kept", r->patch.app);
    ServerChoice server;
    memset(&server, 0, sizeof server);
    if (have > 0 && r->patch.servers[0]) srv_choice(r->patch.servers, &server);
    LOCK;
    Status *s = &A.status[i];
    memset(s, 0, sizeof *s);
    s->state = state;
    s->server = server;
    s->server_ms = SRV_UNKNOWN;
    if (have > 0) {
        s->patch = r->patch;
        snprintf(s->link, sizeof s->link, "%s", r->link);
    }
    match(i);
    UNLOCK;
    free(r);
}

// The game on the screen, or the selected one. With the lock, and only when there are games.
static int current(void) { return A.order[A.selected]; }

// Whether opening the game shows its patches. With nothing to choose it is the page of the one that it uses, or that says there is none.
static int has_list(const Status *s) { return s->offers > (s->item >= 0) && s->state != GAME_UNREADABLE; }

// The patches of the current game: the one in use, then those for its version, then the rest. With the lock.
static void view_list(int keep) {   // keep: the one that stays picked
    A.nview = 0;
    if (!A.view || !A.ngames) return;
    const int i = current();
    const Status *s = &A.status[i];
    if (s->state != GAME_NONE) A.view[A.nview++] = s->item >= 0 ? s->item : USED;
    for (int fits = 1; fits >= 0; fits--)
        for (int k = 0; k < A.nitems; k++)
            if (!A.items[k].gone && k != s->item && !strcmp(A.items[k].patch.title, A.games[i].title) && patch_fits(&A.items[k].patch, A.games[i].version) == fits)
                A.view[A.nview++] = k;
    int at = -1;
    for (int k = 0; k < A.nview; k++)
        if (A.view[k] == keep) at = k;
    A.picked = at < 0 ? 0 : at;
    if (A.place == ON_ITEM && at < 0) A.place = ON_LIST;
    // What the screen shows may have changed under it.
    if (A.place == ON_GAME && s->state == GAME_NONE && has_list(s)) A.place = ON_LIST;
    if ((A.place == ON_LIST || A.place == ON_ITEM) && !has_list(s)) A.place = ON_GAME;
}

static void open_game(void) {   // with the lock
    A.place = has_list(&A.status[current()]) ? ON_LIST : ON_GAME;
    A.news = 0;
    view_list(A.status[current()].item);
    SDL_CondBroadcast(A.wake);   // for the pictures
}

// The games with a patch first, then those that there are patches for, each part in the console's order. follow: the game that stays
// selected, -1 for the same place.
static void sort_games(int follow) {
    LOCK;
    const int was = A.picked < A.nview ? A.view[A.picked] : USED;
    int n = 0;
    for (int part = 0; part < 3; part++)
        for (int i = 0; i < A.ngames; i++)
            if ((A.status[i].state != GAME_NONE ? 0 : A.status[i].offers ? 1 : 2) == part) A.order[n++] = i;
    for (int k = 0; k < n; k++)
        if (A.order[k] == follow) A.selected = k;
    view_list(was);
    UNLOCK;
}

static void summary(void) {
    int ready = 0, wait = 0, newer = 0, more = 0;
    LOCK;
    for (int i = 0; i < A.ngames; i++) {
        const Status *s = &A.status[i];
        const int trouble = s->state > GAME_READY || s->gone >= 0 || s->no_key[0];
        wait += trouble;
        newer += !trouble && s->newer;
        ready += s->state == GAME_READY && !trouble;
        more += s->more > 0;
    }
    const int own_system = !A.info.is_atmosphere || !A.info.emummc, no_login = A.no_login;
    const ListState list = A.list;
    UNLOCK;
    char text[120];
    if (own_system) {
        note(TONE_WARN, "This isn't an emuMMC, so patches can't be installed.");
    } else if (no_login) {
        note(TONE_WARN, "Your games can't use your account yet. Press X to try again.");
    } else if (wait) {
        snprintf(text, sizeof text, wait == 1 ? "%d game needs you" : "%d games need you", wait);
        note(TONE_WARN, text);
    } else if (list == LIST_TOO_NEW) {
        note(TONE_WARN, "Infinity's patches need a newer version of this app.");
    } else if (list != LIST_FRESH) {
        note(TONE_WARN, "Infinity's patches can't be loaded right now.");
    } else if (newer) {
        snprintf(text, sizeof text, newer == 1 ? "%d update is there" : "%d updates are there", newer);
        note(TONE_GOOD, text);
    } else if (ready) {
        snprintf(text, sizeof text, ready == 1 ? "%d game is ready to play" : "%d games are ready to play", ready);
        note(TONE_GOOD, text);
    } else {
        note(TONE_PLAIN, more ? "Open a game to choose a patch." : "There are no patches for your games yet.");
    }
}

// ---- Infinity's list
// Pictures that no entry of the list has any more leave the card.
static void drop_pictures(void) {
    char path[FSX_PATH], rel[140];
    DIR *d = card(path, "config/infinity/pictures") ? opendir(path) : NULL;
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        int used = e->d_name[0] == '.' || strlen(e->d_name) > 100;
        for (int k = 0; k < A.nitems && !used; k++) used = A.items[k].picture[0] && !strncmp(e->d_name, A.items[k].picture, 64);
        snprintf(rel, sizeof rel, "config/infinity/pictures/%.100s", e->d_name);
        if (!used && card(path, rel)) fsx_remove(path);
    }
    closedir(d);
}

// The apps that have another short name than before. The list comes with the new one, and what is on the card may have the old one.
static void load_names(void) {
    char url[300], *text = malloc(NAMES_BYTES + 2);
    snprintf(url, sizeof url, "%s/identity/v1/keys", INF_IDENTITY);
    const PlatHttpResult h = text ? plat_http("GET", url, NULL, NULL, text, NAMES_BYTES + 2, 10000) : (PlatHttpResult){0};
    LOCK;
    const int n = h.status == 200 && h.length <= NAMES_BYTES ? names_read(text) : -1;
    UNLOCK;
    sys_log("names: http %d, %d changed%s", h.status, n, n < 0 || names_keep() ? "" : ", not kept");
    free(text);
}

// Asks Infinity for its list, which is good for a minute. 1 when it is there and fresh. Without an answer the last one is shown.
static int load_list(void) {
    if (A.list == LIST_FRESH && SDL_GetTicks() - A.list_ms < 60000) return 1;
    busy(-1, "Looking at Infinity's list");
    char url[300], path[FSX_PATH], *text = malloc(LIST_BYTES + 2);
    ListItem *items = NULL;
    ListState state = LIST_NONE;
    int n = LIST_NOT;
    snprintf(url, sizeof url, "%s/identity/v1/crossplay/switch", INF_IDENTITY);
    const PlatHttpResult h = text ? plat_http("GET", url, NULL, NULL, text, LIST_BYTES + 2, 20000) : (PlatHttpResult){0};
    if (h.status == 200) load_names();
    if (h.status == 200) n = h.length > LIST_BYTES ? LIST_NEWER : list_read(text, here, &items);
    if (n >= 0) state = LIST_FRESH;
    if (n == LIST_NEWER) state = LIST_TOO_NEW;
    sys_log("list: http %d, %u bytes, %d entries", h.status, (unsigned)h.length, n);
    if (card(path, "config/infinity/list.txt") && state != LIST_TOO_NEW) {
        char *last = fsx_state_read(path, LIST_BYTES + 16);
        if (state == LIST_FRESH && (!last || strcmp(last, text))) fsx_state_write(path, text);
        if (state == LIST_NONE && last && (n = list_read(last, here, &items)) >= 0) state = LIST_OLD;
        free(last);
    }
    free(text);
    if (items) n = list_drop_older(items, n);
    Picture *pictures = items ? calloc((size_t)n + 1, sizeof *pictures) : NULL;
    int *view = items ? calloc((size_t)n + 2, sizeof *view) : NULL;
    LOCK;
    if (pictures && view) {
        char app[64] = "", title[17] = "";
        if (A.picked < A.nview && A.view[A.picked] != USED) {
            snprintf(app, sizeof app, "%s", A.items[A.view[A.picked]].patch.app);
            snprintf(title, sizeof title, "%s", A.items[A.view[A.picked]].patch.title);
        }
        // A picture that isn't in the new list stays in memory: the drawing thread may be using it just now.
        for (int o = 0; o < A.nitems; o++)
            for (int k = 0; A.pictures[o].data && k < n; k++)
                if (!strcmp(items[k].picture, A.items[o].picture)) pictures[k] = A.pictures[o];
        free(A.items), free(A.pictures), free(A.view);
        A.items = items, A.pictures = pictures, A.view = view, A.nitems = n;
        for (int i = 0; i < A.ngames; i++) match(i);
        view_list(app[0] ? list_find(items, n, app, title) : USED);
    } else {
        free(items), free(pictures), free(view);
        if (state == LIST_FRESH) state = LIST_NONE;
    }
    A.list = state;
    A.list_ms = SDL_GetTicks();
    UNLOCK;
    if (state == LIST_FRESH) drop_pictures();
    return state == LIST_FRESH;
}

// The picture that is on the screen and not here yet, -1 for none. With the lock.
static int next_picture(void) {
    if (A.place != ON_LIST && A.place != ON_ITEM) return -1;
    for (int k = A.picked < 4 ? 0 : A.picked - 4; k < A.picked + 8 && k < A.nview; k++)
        if (A.view[k] != USED && A.items[A.view[k]].picture[0] && !A.pictures[A.view[k]].tried) return A.view[k];
    return -1;
}

static void load_picture(int k) {   // without the lock: only this thread changes the list
    char rel[120], url[400], path[FSX_PATH], hash[65], why[200];
    const char *want = A.items[k].picture;
    size_t n = 0;
    char *data = NULL;
    snprintf(rel, sizeof rel, "config/infinity/pictures/%s.png", want);
    snprintf(url, sizeof url, "%s/identity/v1/crossplay/pictures/%s.png", INF_IDENTITY, want);
    if (card(path, rel)) {
        if ((!fsx_hash(path, hash) || strcmp(hash, want)) && fsx_mkdirs(path)) sys_download(url, path, LIST_PICTURE, NULL, NULL, why, sizeof why);
        if (fsx_hash(path, hash) && !strcmp(hash, want)) data = fsx_read(path, LIST_PICTURE, &n);
        else fsx_remove(path);
    }
    if (data && !list_picture_ok(data, n)) {
        free(data);
        data = NULL;
    }
    LOCK;
    A.pictures[k] = (Picture){(uint8_t *)data, n, 1};
    UNLOCK;
}

// What Infinity took back is turned off where it was turned on from the list. A patch that the player added by its link stays, for that
// was their own choice; its page tells them. The last list changes nothing, for Infinity may have said something else since.
static void take_back(void) {
    char text[600] = "", why[200];
    size_t n = 0;
    if (A.list != LIST_FRESH) return;
    for (int i = 0; i < A.ngames; i++) {
        LOCK;
        const Status s = A.status[i];
        ListItem t;
        if (s.gone >= 0) t = A.items[s.gone];
        UNLOCK;
        if (s.gone < 0 || !s.patch.app[0] || sys_game_running(A.games[i].title)) continue;
        busy(-1, "Removing the patch from %s", A.games[i].name);
        sys_busy(1);
        const InstResult result = inst_remove(A.games[i].title, NULL, why, sizeof why);
        sys_busy(0);
        sys_log("taken back: %s %s -> %d", A.games[i].title, s.patch.name, (int)result);
        look_at(i);
        if (result == INST_OK && n < sizeof text)
            n += (size_t)snprintf(text + n, sizeof text - n, "%s%s for %s. %s", n ? "\n" : "", s.patch.name, A.games[i].name, t.about);
    }
    if (!n) return;
    LOCK;
    // Never over something else that the player has to read, such as the PIN of a new account.
    if (A.ask == ASK_NONE) announce("Infinity took a patch back", "The app turned it off, and the game is as it was before:\n%s", text);
    UNLOCK;
}

// ---- the player's sign-in, for the patches that play as them
// A patch gets a key that plays one app and does nothing else. For one from the list it is the app that has it there. One that was added
// by its link names its app itself, and anybody can write any app into a file: so the server gives a key only to that app's developer and
// its testers.
static const char *app_of(int i) {   // "": it gets no key of its own
    const Status *s = &A.status[i];
    if (s->state == GAME_NONE || s->state == GAME_UNREADABLE || !s->patch.login) return "";
    return names_now(s->patch.app[0] ? s->patch.app : s->patch.servers);
}

static AppKey app_login(const char *app, int testing, char *out, size_t cap, char *why, size_t why_cap) {
    LOCK;
    Account a = A.account;
    UNLOCK;
    char key[128] = "";
    AppKey got = KEY_FAILED;
    if (!a.name[0]) snprintf(why, why_cap, "This patch plays as you. Sign in to Infinity first.");
    else if (!account_uid(INF_IDENTITY, &a)) snprintf(why, why_cap, "Infinity didn't answer. Check the console's internet connection.");
    else got = account_app_key(INF_IDENTITY, &a, app, testing, key, why, why_cap);
    if (got == KEY_OK) {
        LOCK;
        if (!strcmp(A.account.key, a.key)) memcpy(A.account.uid, a.uid, sizeof a.uid);
        UNLOCK;
        memcpy(a.key, key, sizeof key);
        if (!account_login(&a, out, cap)) got = KEY_FAILED;
    }
    memset(key, 0, sizeof key);
    memset(&a, 0, sizeof a);
    return got;
}

// An app has one key here: a new one ends the one before. So all of its patches get the new one, whichever games they are for. Those by link get
// it only when it was made for testing. Otherwise they lose theirs, which has ended, and share_login asks for them.
static int hand_out(const char *app, const char *text, int testing) {
    int ok = 1;
    for (int i = 0; i < A.ngames; i++)
        if (names_same(app_of(i), app)) ok = inst_give_login(A.games[i].title, A.status[i].patch.app[0] || testing ? text : NULL) && ok;
    return ok;
}

// Whoever has no login for this player gets one. 0 when that has to be tried again. A refusal of a patch by link is an answer: it plays without.
static int sign_app_in(const char *app, const Account *a) {
    char text[300] = "", why[240] = "";
    int linked = 0, missing = 0, listed_missing = 0;
    for (int i = 0; i < A.ngames; i++) {
        if (strcmp(app_of(i), app)) continue;
        const int none = !inst_login_is(A.games[i].title, a->name, a->uid), listed = A.status[i].patch.app[0] != 0;
        linked += !listed, missing += none, listed_missing += none && listed;
    }
    if (!missing) return 1;
    int ok = 1;
    AppKey got = KEY_REFUSED;
    if (linked) {
        got = app_login(app, 1, text, sizeof text, why, sizeof why);
        sys_log("login: testing %s: %s", app, got == KEY_OK ? "yes" : why);
        if (got == KEY_FAILED) return 0;
        LOCK;
        for (int i = 0; i < A.ngames; i++)
            if (!strcmp(app_of(i), app) && !A.status[i].patch.app[0]) snprintf(A.status[i].no_key, sizeof A.status[i].no_key, "%s", got == KEY_OK ? "" : why);
        UNLOCK;
        for (int i = 0; got == KEY_REFUSED && i < A.ngames; i++)
            if (!strcmp(app_of(i), app) && !A.status[i].patch.app[0]) ok = inst_give_login(A.games[i].title, NULL) && ok;
    }
    if (got == KEY_OK) ok = hand_out(app, text, 1) && ok;
    else if (listed_missing) {
        got = app_login(app, 0, text, sizeof text, why, sizeof why);
        if (got != KEY_OK) sys_log("login: %s: %s", app, why);
        ok = got == KEY_OK && hand_out(app, text, 0) && ok;
        LOCK;
        if (got == KEY_REFUSED && A.ask == ASK_NONE) announce("Your games can't sign in", "%s", why);   // only the player can do something about it
        UNLOCK;
    }
    memset(text, 0, sizeof text);
    return ok;
}

static void share_login(void) {
    int ok = 1, wants = 0;
    LOCK;
    Account a = A.account;
    for (int i = 0; i < A.ngames; i++) {
        Status *s = &A.status[i];
        const int login = s->state != GAME_NONE && s->state != GAME_UNREADABLE && s->patch.login;
        wants += login;
        if (login && !app_of(i)[0]) snprintf(s->no_key, sizeof s->no_key, "The patch doesn't say which app it belongs to.");
    }
    UNLOCK;
    if (a.name[0] && wants) {
        busy(-1, "Signing your games in");
        ok = account_uid(INF_IDENTITY, &a);
        LOCK;
        if (!strcmp(A.account.key, a.key)) A.account = a;
        UNLOCK;
    }
    if (!inst_clean_logins(a.name[0] ? a.key : NULL)) ok = 0;
    for (int i = 0; i < A.ngames && a.uid[0]; i++) {
        const char *app = app_of(i);
        int first = app[0] != 0;
        for (int k = 0; k < i && first; k++) first = strcmp(app_of(k), app) != 0;
        if (first && !sign_app_in(app, &a)) ok = 0;
    }
    memset(&a, 0, sizeof a);
    sys_log("login for the games: %s", ok ? "done" : "failed");
    LOCK;
    A.no_login = !ok;
    UNLOCK;
}

static int renew_login(int i, char *why, size_t cap) {   // of a patch from the list
    char text[300] = "";
    const int ok = app_login(app_of(i), 0, text, sizeof text, why, cap) == KEY_OK && hand_out(app_of(i), text, 0);
    memset(text, 0, sizeof text);
    share_login();
    return ok;
}

// ---- the servers, from Infinity's directory
typedef struct {
    Server *list;
    int n;
    SDL_atomic_t next;
} Measuring;

static int SDLCALL measure_some(void *user) {
    Measuring *m = user;
    for (int k; (k = SDL_AtomicAdd(&m->next, 1)) < m->n;) {
        char host[SRV_ADDRESS];
        int port;
        LOCK;
        const int stop = A.stop;
        UNLOCK;
        if (stop) break;
        srv_place(m->list[k].address, host, sizeof host, &port);
        const int ms = sys_distance(host, port);
        m->list[k].ms = ms < 0 ? SRV_SILENT : ms;
    }
    return 0;
}

static void measure(Server *list, int n) {   // six at a time
    Measuring m = {list, n < SRV_MEASURED ? n : SRV_MEASURED, {0}};
    SDL_Thread *more[5];
    int started = 0;
    while (started < 5 && started < m.n - 1 && (more[started] = SDL_CreateThreadWithStackSize(measure_some, "distance", 128 * 1024, &m))) started++;
    measure_some(&m);
    for (int i = 0; i < started; i++) SDL_WaitThread(more[i], NULL);
}

// The servers of a game in the directory, and how far each is. Good for a minute. Without an answer the last ones stay.
static void load_servers(const char *id, const ServerChoice *in_use, const char *identity) {
    if (A.servers_fresh && !strcmp(A.servers_id, id) && SDL_GetTicks() - A.servers_ms < 60000) return;
    busy(-1, "Looking at the servers");
    char url[300], *text = malloc(SRV_BYTES + 2);
    Server *list = NULL;
    int n = SRV_NOT;
    snprintf(url, sizeof url, "%s/v2/%s/listings", INF_DIRECTORY, id);
    const PlatHttpResult h = text && !A.no_directory ? plat_http("GET", url, NULL, NULL, text, SRV_BYTES + 2, 10000) : (PlatHttpResult){0};
    if (h.status == 200 && h.length <= SRV_BYTES) n = srv_read(text, &list);
    free(text);
    sys_log("servers: %s, http %d, %d listed", id, h.status, n);
    const int fresh = n >= 0, stay = !fresh && !strcmp(A.servers_id, id) && A.nservers;
    if (!stay) {
        srv_sort(list, n, identity);   // only so many are measured: the official ones first, after the one in use
        n = srv_keep(&list, n, in_use, identity);
        measure(list, n);
    }
    LOCK;
    if (!stay) {
        free(A.servers);
        A.servers = list, A.nservers = n;
        snprintf(A.servers_id, sizeof A.servers_id, "%s", id);
    }
    A.no_directory = !h.status;
    A.servers_fresh = fresh;
    A.servers_ms = SDL_GetTicks();
    UNLOCK;
}

static const char *accounts_of(const Patch *p) { return p->login ? INF_IDENTITY : NULL; }   // for srv_usable

static void take_server(ServerChoice *c, const Server *s) {
    memcpy(c->address, s->address, sizeof c->address);
    memcpy(c->name, s->name, sizeof c->name);
}

// Leaves the game's patch the server it plays on: the one that the player picked, else srv_automatic. When none answers, it
// is the one from before. 0 when the card refused.
static int settle(int i) {
    const char *title = A.games[i].title;
    LOCK;
    const Status s = A.status[i];
    UNLOCK;
    if (s.state == GAME_NONE || s.state == GAME_UNREADABLE) return 1;
    if (!s.patch.servers[0]) {   // a version before this one may have had a choice
        if (!sys_game_running(title)) inst_give_server(title, NULL);
        return 1;
    }
    const char *identity = accounts_of(&s.patch);
    ServerChoice c = s.server;
    char text[SRV_ADDRESS + SRV_NAME + 40], picked[SRV_ADDRESS] = "";
    load_servers(s.patch.servers, &c, identity);
    LOCK;
    if (A.server_at > 0 && A.server_at <= A.nservers) memcpy(picked, A.servers[A.server_at - 1].address, sizeof picked);
    srv_sort(A.servers, A.nservers, identity);
    int k = srv_find(A.servers, A.nservers, c.address);
    if (k >= 0) A.status[i].server_ms = A.servers[k].ms;
    if (k >= 0 && !srv_usable(&A.servers[k], identity)) {   // the game had another patch then, one that needs no account
        k = -1;
        c.chosen = 0, c.address[0] = c.name[0] = 0;
    }
    const int best = c.chosen ? -1 : srv_automatic(A.servers, A.nservers, identity);
    if (best >= 0) k = best;
    if (k >= 0) take_server(&c, &A.servers[k]);
    const int ms = k >= 0 ? A.servers[k].ms : SRV_UNKNOWN;
    A.server_at = A.server_at < 0 ? (c.chosen ? k + 1 : 0) : srv_find(A.servers, A.nservers, picked) + 1;
    UNLOCK;
    sys_log("servers: %s on %s, %d ms, %s", title, c.address[0] ? c.address : "the one built in", ms, c.chosen ? "picked" : "automatic");
    // An open game has read the file already, and the console doesn't like it changed under it.
    if (sys_game_running(title)) return 1;
    const int ok = c.address[0] ? srv_text(&c, text, sizeof text) && srv_remember(&c) && inst_give_server(title, text) : inst_give_server(title, NULL);
    if (!ok) sys_log("servers: %s didn't get its server", title);
    LOCK;
    if (ok) A.status[i].server = c, A.status[i].server_ms = ms;
    UNLOCK;
    return ok;
}

static void find_servers(void) {
    int none = 0;
    A.no_directory = 0;
    for (int i = 0; i < A.ngames; i++) {
        settle(i);
        none += A.status[i].patch.servers[0] && !A.status[i].server.address[0];
    }
    LOCK;
    A.no_server = none;
    UNLOCK;
}

static int is_open(int i);

static void pick_server(int i, const char *address) {   // "": the automatic one
    char text[200];
    if (is_open(i)) return;
    LOCK;
    ServerChoice c = A.status[i].server;
    const int k = srv_find(A.servers, A.nservers, address);
    if (k >= 0) take_server(&c, &A.servers[k]);
    c.chosen = k >= 0;
    if (k >= 0 || !address[0]) A.status[i].server = c;
    UNLOCK;
    if (!settle(i)) {
        srv_choice(A.status[i].patch.servers, &c);
        LOCK;
        A.status[i].server = c;
        UNLOCK;
        announce("The server wasn't changed", "The SD card can't be written.");
        return;
    }
    LOCK;
    c = A.status[i].server;
    snprintf(text, sizeof text, c.chosen ? "%.80s plays on %.80s now." : c.name[0] ? "%.80s plays on %.80s now, the automatic choice." : "%.80s gets its server by itself.", A.games[i].name, c.name);
    if (A.place == ON_SERVERS) A.place = A.back;   // unless the player left it already
    note(TONE_GOOD, text);
    A.news = 1;
    UNLOCK;
}

// 0 when Infinity doesn't take this console's sign-in any more. The player is told why: only they can do something about it.
static int still_in(void) {
    char why[240];
    LOCK;
    Account a = A.account;
    UNLOCK;
    for (int i = 0; i < A.ngames; i++)
        if (sys_game_running(A.games[i].title)) return 1;   // it may play with the same key
    if (!a.name[0]) return 1;
    busy(-1, "Looking at your account");
    const AccountSays says = account_check(INF_IDENTITY, &a, why, sizeof why);
    memset(&a, 0, sizeof a);
    if (says != ACCOUNT_REFUSED) return 1;
    sys_log("account: refused: %s", why);
    LOCK;
    A.no_login = 1;
    if (A.ask == ASK_NONE) announce("Your games can't sign in", "%s", why);
    UNLOCK;
    return 0;
}

static void look_at_all(void) {
    busy(-1, "Looking at your patches");
    LOCK;
    names_load();
    UNLOCK;
    for (int i = 0; i < A.ngames; i++) look_at(i);
    load_list();
    take_back();
    sort_games(-1);
    find_servers();
    if (still_in()) share_login();
    summary();
}

static void look_again(void) {   // at the web only
    LOCK;
    const int i = A.ngames ? current() : -1;
    UNLOCK;
    load_list();
    take_back();
    sort_games(i);
    find_servers();
    if (still_in()) share_login();
    summary();
}

// ---- a patch from its link
static int is_open(int i) {
    if (!sys_game_running(A.games[i].title)) return 0;
    announce("The game is open", "Close %s first, then try again.", A.games[i].name);
    return 1;
}

// Installs A.found. replace: another mod's files may be moved away for it.
static void put_on(int replace) {
    char zip[FSX_PATH], why[240] = "", text[200];
    LOCK;
    const Found f = A.found;
    const int same = f.update && !strcmp(A.status[f.game].patch.hash, f.patch.hash) && A.status[f.game].state == GAME_READY;
    UNLOCK;
    const SysGame *g = &A.games[f.game];
    if (is_open(f.game) || !waiting_zip(zip)) return;
    char login[300] = "";
    if (f.by[0] && f.patch.login) {   // first, for without it the patch is of no use
        busy(-1, "Getting a key for %s", f.patch.name);
        if (app_login(f.patch.app, 0, login, sizeof login, why, sizeof why) != KEY_OK) {
            drop_zip();
            announce("It can't be turned on", "%s", why);
            return;
        }
    }
    busy(-1, "Installing the patch for %s", g->name);
    sys_busy(1);
    const InstResult result = inst_install(&f.patch, f.link, zip, replace, why, sizeof why);
    sys_busy(0);
    sys_log("install: %s %s %s -> %d %s", g->title, f.patch.name, f.patch.version, (int)result, why);
    look_at(f.game);
    // share_login sees what is missing after this. A patch by link gets a new key each time, for the player may have ended the last one.
    if (result == INST_OK && login[0]) hand_out(f.patch.app, login, 0);
    else if (result == INST_OK && f.patch.login) inst_give_login(g->title, NULL);
    memset(login, 0, sizeof login);
    if (result == INST_CONFLICT) {
        LOCK;
        snprintf(A.found.in_the_way, sizeof A.found.in_the_way, "%s", why);
        A.ask = ASK_REPLACE;
        UNLOCK;
        return;
    }
    drop_zip();
    sort_games(f.game);
    if (result == INST_STUCK) announce("It can't be installed", "Files of the patch that is there now were changed. Remove that patch first, then add this one.");
    else if (result != INST_OK) announce("It can't be installed", "%s", why);
    settle(f.game);
    share_login();
    summary();
    if (result != INST_OK) return;
    const char *no_key = A.status[f.game].no_key;
    if (no_key[0]) announce("It plays without your account", "%s %s is in place, but it doesn't get your sign-in. %s", f.patch.name, f.patch.version, no_key);
    if (same) snprintf(text, sizeof text, "You have the newest version.");
    else snprintf(text, sizeof text, f.update ? "%s is now version %s." : f.by[0] ? "%s %s is on." : "%s %s is installed.", f.patch.name, f.patch.version);
    LOCK;
    A.typed[0] = 0;
    if (A.place != ON_GAMES) A.place = ON_GAME;   // the page of the patch in use
    if (!A.no_login && !no_key[0]) {
        note(TONE_GOOD, text);
        A.news = 1;
    }
    UNLOCK;
}

static int own_system(void) { return !A.info.is_atmosphere || !A.info.emummc; }

// Whether a patch is for the version of the game that is here: 0 and the reason.
static int fits_game(const Patch *p, const SysGame *g, char *why, size_t cap) {
    char versions[180];
    if (patch_fits(p, g->version)) return 1;
    patch_versions(p, versions, sizeof versions);
    snprintf(why, cap, "%s %s is for version %s of %s. Yours is %s.", p->name, p->version, versions, g->name, g->version);
    return 0;
}

// Why this patch can't be used here: 0 and the reason.
static int suits(const Found *f, int update, char *why, size_t cap) {
    if (f->game < 0) return snprintf(why, cap, "%s is for a game that isn't on this console (%s).", f->patch.name, f->patch.title), 0;
    const SysGame *g = &A.games[f->game];
    if (!fits_game(&f->patch, g, why, cap)) return 0;
    if (update < 0) return 1;
    if (f->game != update) return snprintf(why, cap, "The link now leads to a patch for %s. Nothing was changed.", g->name), 0;
    const char *signer = A.status[update].patch.signer;
    if (signer[0] && strcmp(signer, f->patch.signer))
        return snprintf(why, cap, "It isn't signed by the one who made yours, so nothing was changed. If you trust it, remove the patch and add it again."), 0;
    return 1;
}

// Gets the patch behind a link. update: the game that has it already, -1 for a new one, which the player is asked about.
// want: what Infinity's list says it is, NULL for a link of the player's own. Any other file than that is refused unopened.
// agreed: the player just took it at their own risk.
static void fetch(const char *link, int update, const ListItem *want, int agreed) {
    char zip[FSX_PATH], why[400] = "", host[80];
    Found f;
    memset(&f, 0, sizeof f);
    f.game = -1;
    f.update = update >= 0;
    snprintf(f.link, sizeof f.link, "%s", link);
    if (want) snprintf(f.by, sizeof f.by, "%s", want->developer[0] ? want->developer : "somebody");
    if (!A.info.is_atmosphere || !A.info.emummc) {
        announce("Not on this system", "Patches are only installed on an emuMMC, so that the console's own system stays as it is.");
        return;
    }
    if (update >= 0 && is_open(update)) return;
    link_host(link, host, sizeof host);
    busy(-1, "Getting the patch from %s", host);
    if (!waiting_zip(zip) || !fsx_mkdirs(zip) || !sys_download(link, zip, want ? want->size : PATCH_MAX, NULL, NULL, why, sizeof why)) {
        drop_zip();
        announce("The patch can't be fetched", "%s\n%s", why[0] ? why : "The SD card can't be written.", link);
        return;
    }
    char hash[65];
    if (want && (!fsx_hash(zip, hash) || strcmp(hash, want->patch.hash))) {
        drop_zip();
        sys_log("patch: %s isn't the file on the list", want->patch.app);
        announce("This isn't the file on the list", "The file on %s was changed since %s was put on Infinity's list. The app didn't open it, and nothing was changed.", host, want->patch.name);
        return;
    }
    int ok = patch_read(zip, &f.patch, why, sizeof why);
    if (want && ok) {
        const char *other = list_differs(want, &f.patch);
        memcpy(f.patch.app, want->patch.app, sizeof f.patch.app);
        memcpy(f.patch.name, want->patch.name, sizeof f.patch.name);
        if (other) snprintf(why, sizeof why, "Infinity's list says something else about its %s than the patch itself. Nothing was changed.", other);
        ok = !other;
    }
    for (int i = 0; ok && i < A.ngames; i++)
        if (!strcmp(A.games[i].title, f.patch.title)) f.game = i;
    ok = ok && suits(&f, update, why, sizeof why);
    sys_log("patch: %s %s for %s from %s: %s", f.patch.name, f.patch.version, f.patch.title, host, ok ? "fits" : why);
    if (!ok || is_open(f.game)) {
        drop_zip();
        if (!ok) announce("The patch can't be used", "%s", why);
        return;
    }
    // An update is what the player asked for already, unless it takes something back or wants more than before.
    const Patch *now = &A.status[f.game].patch;
    // Nor does somebody who just said yes to it have to say it again, unless it takes another patch's place.
    const int ask = update < 0 ? !agreed || A.status[f.game].state != GAME_NONE : upd_semver_older(f.patch.version, now->version) || (f.patch.login && !now->login);
    LOCK;
    A.found = f;
    if (ask) A.ask = ASK_USE;
    UNLOCK;
    if (!ask) put_on(0);
}

// Turns a patch of the list on, or brings it up to date. The list is asked again first, for the app may have been open for days.
static void from_list(const char *app, const char *title, int agreed) {
    ListItem want;
    char why[400] = "";
    const int fresh = load_list(), g = game_of(title);
    take_back();
    if (g >= 0) sort_games(g);
    LOCK;
    const int k = fresh ? list_find(A.items, A.nitems, app, title) : -1, told = A.ask != ASK_NONE, newer_app = A.list == LIST_TOO_NEW;
    if (k >= 0) want = A.items[k];
    const Status s = A.status[g < 0 ? 0 : g];
    UNLOCK;
    if (g < 0 || told) return;
    const int update = s.state != GAME_NONE && names_same(s.patch.app, app) ? g : -1;
    if (newer_app) {
        announce("The app is too old", "Infinity's list needs a newer version of this app. What is installed stays as it is.");
    } else if (!fresh) {
        announce("Infinity can't be reached", "Its list says which file is the right one, so the app needs it for this. Check the console's internet connection and try again.");
    } else if (k < 0) {
        announce("Not on the list now", "Infinity's list has no patch from this app for %s now. Nothing was changed.", A.games[g].name);
    } else if (update >= 0 && s.state == GAME_READY && !strcmp(s.patch.hash, want.patch.hash)) {
        // A new key too, in case the old one was ended.
        if (want.patch.login && !is_open(g) && !renew_login(g, why, sizeof why)) {
            announce("Your sign-in wasn't renewed", "%s", why);
            return;
        }
        LOCK;
        note(TONE_GOOD, "You have the newest version.");
        A.news = 1;
        UNLOCK;
    } else if (!fits_game(&want.patch, &A.games[g], why, sizeof why)) {
        sys_log("patch: %s", why);
        announce("The patch can't be used", "%s", why);
    } else if (!want.verified && !own_system() && !list_agreed(app, want.developer)) {
        LOCK;
        memcpy(A.app, want.patch.app, sizeof A.app);
        memcpy(A.app_title, want.patch.title, sizeof A.app_title);
        memcpy(A.maker, want.developer, sizeof A.maker);
        snprintf(A.ask_text, sizeof A.ask_text, "\"%s\" is made by %s, not by Infinity. " AT_OWN_RISK, want.patch.name, want.developer[0] ? want.developer : "somebody");
        A.ask = ASK_COMMUNITY;
        UNLOCK;
        sys_log("community: %s by %s, asked", app, want.developer);
    } else {
        fetch(want.link, update, &want, agreed);
    }
}

static void agreed_to(const char *app, const char *title, const char *maker) {
    if (!list_agree(app, maker)) announce("The SD card can't be written", "So nothing was installed. Check the card.");
    else from_list(app, title, 1);
}

static void signed_change(const SignState *s, void *user) {
    (void)user;
    LOCK;
    A.sign = *s;
    UNLOCK;
}

static int sign_wait(int ms, void *user) {
    (void)user;
    LOCK;
    const uint32_t end = SDL_GetTicks() + (uint32_t)ms;
    while (!A.cancel && !A.stop) {
        const int32_t left = (int32_t)(end - SDL_GetTicks());
        if (left <= 0 || SDL_CondWaitTimeout(A.wake, A.lock, (uint32_t)left) == SDL_MUTEX_TIMEDOUT) break;
    }
    const int go_on = !A.cancel && !A.stop;
    UNLOCK;
    return go_on;
}

static int sign_choose(const char *suggested, const char *error, char name[64], void *user) {
    (void)suggested, (void)error, (void)user;   // both are in A.sign, where the drawing thread finds them
    LOCK;
    A.chosen = 0;
    A.choosing = 1;
    while (!A.chosen && !A.cancel && !A.stop) SDL_CondWait(A.wake, A.lock);
    const int ok = A.chosen > 0;
    snprintf(name, 64, "%s", A.name);
    A.choosing = 0;
    UNLOCK;
    return ok;
}

static void do_sign_in(void) {
    const SignCalls c = {INF_IDENTITY, INF_APP_KEY, signed_change, sign_choose, sign_wait, NULL};
    note(TONE_PLAIN, "");
    const int ok = sign_in(&c);
    LOCK;
    const SignState s = A.sign;
    A.phase = ok ? PHASE_IN : PHASE_OUT;
    if (ok) A.account = s.account;
    memset(&A.sign, 0, sizeof A.sign);
    UNLOCK;
    if (!ok) {
        sys_log("sign-in: %s", s.error);
        note(TONE_BAD, s.error);
        return;
    }
    if (s.pin[0]) {
        announce("Welcome to Infinity", "Your account's PIN is %s. Write it down: it signs you in on a PC and gets your account back. The app "
                                    "shows it only now and doesn't keep it.", s.pin);
    }
    look_at_all();
}

static void do_sign_out(void) {
    busy(-1, "Signing out");
    const int told = sign_out(INF_IDENTITY), gone = inst_clean_logins(NULL);
    sys_log("signed out: told %d, taken from the games %d", told, gone);
    LOCK;
    memset(&A.account, 0, sizeof A.account);
    A.phase = PHASE_OUT;
    UNLOCK;
    note(told > 0 ? TONE_PLAIN : TONE_WARN, told > 0 ? "You are signed out." : !told ? "Signed out here, but Infinity couldn't be told. End this console's key on the website too." :
         "The SD card can't be written, so your sign-in is still on it. Check the card, and end this console's key on the website.");
}

static void do_start(void) {
    busy(-1, "Looking at your games");
    drop_zip();
    const int recovered = inst_recover();
    if (recovered) sys_log("start: %d unfinished change(s) undone", recovered);
    SysInfo info;
    sys_info(&info);
    const int n = sys_games(A.games, SYS_GAMES);
    Account a;
    const int in = account_load(INF_IDENTITY, &a);
    LOCK;
    A.info = info;
    A.ngames = n > 0 ? n : 0;
    for (int i = 0; i < A.ngames; i++) {
        A.order[i] = i;
        A.status[i].item = A.status[i].gone = -1;   // nothing is known yet, and the screen may ask at once
    }
    if (in == 1) A.account = a;
    UNLOCK;
    if (in == 1) look_at_all();
    else inst_clean_logins(NULL);
    LOCK;
    A.phase = in == 1 ? PHASE_IN : PHASE_OUT;
    UNLOCK;
    if (recovered) announce("The last change wasn't finished", recovered > 0 ? "The app was stopped while it changed a game's files. Everything was put "
                        "back as it was. Add the patch again: the app remembers its link." :
                        "The app was stopped while it changed a game's files, and the SD card can't be read well enough to undo it. Check the card.");
}

static void do_remove(int i) {
    const SysGame *g = &A.games[i];
    char why[240] = "", text[200];
    int kept = 0;
    if (is_open(i)) return;
    snprintf(text, sizeof text, A.status[i].patch.app[0] ? "%s is off. The game is as it was before." : "%s is removed. The game is as it was before.", A.status[i].patch.name);
    busy(-1, "Removing the patch from %s", g->name);
    sys_busy(1);
    if (A.status[i].link[0] && !A.status[i].patch.app[0]) inst_keep_link(g->title, A.status[i].link);
    const InstResult result = inst_remove(g->title, &kept, why, sizeof why);
    sys_busy(0);
    sys_log("remove: %s -> %d, %d kept %s", g->title, (int)result, kept, why);
    look_at(i);
    sort_games(i);
    if (result != INST_OK) announce("It wasn't removed", "%s", why[0] ? why : "The SD card can't be written.");
    else if (kept) announce("Removed", "Some files had been changed since the app installed them, so they were left where they are.");
    summary();
    if (result != INST_OK || kept) return;
    LOCK;
    note(TONE_GOOD, text);
    A.news = 1;
    UNLOCK;
}

static int SDLCALL work(void *user) {
    (void)user;
    for (;;) {
        LOCK;
        A.working = 0;
        A.busy[0] = 0;
        while (A.job == JOB_NONE && !A.stop) {
            const int k = next_picture();
            if (k < 0) {
                SDL_CondWait(A.wake, A.lock);
                continue;
            }
            UNLOCK;
            load_picture(k);
            LOCK;
        }
        const Job job = A.job;
        const int i = A.at, stop = A.stop;
        char link[LINK_SIZE], app[64], title[17], maker[64], pick[SRV_ADDRESS];
        memcpy(pick, A.pick, sizeof pick);
        memcpy(maker, A.maker, sizeof maker);
        snprintf(link, sizeof link, "%s", job == JOB_UPDATE ? A.status[i].link : A.typed);
        snprintf(app, sizeof app, "%s", job == JOB_UPDATE ? A.status[i].patch.app : A.app);
        snprintf(title, sizeof title, "%s", job == JOB_UPDATE ? A.games[i].title : A.app_title);
        A.job = JOB_NONE;
        A.working = 1;
        A.cancel = 0;
        UNLOCK;
        if (stop) return 0;
        if (job == JOB_START) do_start();
        if (job == JOB_SIGN_IN) do_sign_in();
        if (job == JOB_SIGN_OUT) do_sign_out();
        if (job == JOB_LOOK) look_at_all();
        if (job == JOB_LIST) look_again();
        if (job == JOB_ADD) fetch(link, -1, NULL, 0);
        if (job == JOB_AGREED) agreed_to(app, title, maker);
        if (job == JOB_TURN_ON || (job == JOB_UPDATE && app[0])) from_list(app, title, 0);
        else if (job == JOB_UPDATE) fetch(link, i, NULL, 0);
        if (job == JOB_INSTALL || job == JOB_REPLACE) put_on(job == JOB_REPLACE);
        if (job == JOB_REMOVE) do_remove(i);
        if (job == JOB_SERVERS) A.no_directory = 0, settle(i);
        if (job == JOB_PICK) pick_server(i, pick);
    }
}

static void start_job(Job job, int at) {   // with the lock; the buttons that lead here do nothing while something runs
    A.job = job;
    A.at = at;
    A.working = 1;
    SDL_CondBroadcast(A.wake);
}

// ---- the screens
static void hint(UiView *v, char key, const char *text) {
    if (v->nhints >= 6) return;
    v->hints[v->nhints].key = key;
    snprintf(v->hints[v->nhints++].text, sizeof v->hints[0].text, "%s", text);
}

static void question(UiView *v, const char *title, const char *yes, const char *no, const char *format, ...) {
    va_list list;
    v->asking = 1;
    snprintf(v->ask_title, sizeof v->ask_title, "%s", title);
    snprintf(v->ask_yes, sizeof v->ask_yes, "%s", yes);
    snprintf(v->ask_no, sizeof v->ask_no, "%s", no);
    va_start(list, format);
    vsnprintf(v->ask_text, sizeof v->ask_text, format, list);
    va_end(list);
}

static const char *how_far(int ms, char out[24]) {
    if (ms >= 0) snprintf(out, 24, "  \xC2\xB7  %d ms", ms);
    else snprintf(out, 24, "%s", ms == SRV_SILENT ? "  \xC2\xB7  no answer" : "");
    return out;
}

static void server_line(UiGame *c, const Status *s) {   // the game's third line
    char host[SRV_ADDRESS], far[24];
    if (s->state == GAME_NONE || s->state == GAME_UNREADABLE) return;
    if (!s->patch.servers[0]) {
        if (s->patch.login) snprintf(c->server, sizeof c->server, "server: built into the patch");
        return;
    }
    srv_place(s->server.address, host, sizeof host, NULL);
    c->server_tone = host[0] && s->server_ms != SRV_SILENT ? TONE_NEW : TONE_WARN;
    snprintf(c->server, sizeof c->server, "server: %.110s%s", host[0] ? host : "not known yet", host[0] ? how_far(s->server_ms, far) : "");
}

static void fill_card(UiGame *c, int i) {
    static const struct { const char *pill; UiTone tone; } looks[] = {
        [GAME_NONE] = {"", TONE_PLAIN},
        [GAME_READY] = {"Ready", TONE_GOOD},
        [GAME_VERSION] = {"Other version", TONE_WARN},
        [GAME_CHANGED] = {"Changed", TONE_WARN},
        [GAME_UNREADABLE] = {"Problem", TONE_BAD},
    };
    const SysGame *g = &A.games[i];
    const Status *s = &A.status[i];
    char host[80], versions[180], more[40] = "";
    memset(c, 0, sizeof *c);
    if (s->more) snprintf(more, sizeof more, "  \xC2\xB7  %d more available", s->more);
    snprintf(c->key, sizeof c->key, "%s", g->title);
    snprintf(c->name, sizeof c->name, "%s", g->name);
    snprintf(c->pill, sizeof c->pill, "%s", looks[s->state].pill);
    c->tone = looks[s->state].tone;
    c->dim = s->state == GAME_NONE && !s->offers;
    c->icon = g->icon;
    c->icon_size = g->icon_size;
    link_host(s->link, host, sizeof host);
    patch_versions(&s->patch, versions, sizeof versions);
    if (s->state == GAME_NONE) {
        snprintf(c->detail, sizeof c->detail, "%s", s->more ? "No patch chosen yet" : s->offers ? "There are patches, but for another version of the game" : "No patch");
        if (s->more) snprintf(c->pill, sizeof c->pill, s->more == 1 ? "%d patch available" : "%d patches available", s->more);
        if (s->more) c->tone = TONE_NEW;
    }
    if (s->state == GAME_READY)
        snprintf(c->detail, sizeof c->detail, "%s %s%s%s%s", s->patch.name, s->patch.version, s->patch.app[0] ? "" : host[0] ? "  \xC2\xB7  from " : "", s->patch.app[0] ? "" : host, more);
    if (s->state == GAME_READY && s->newer) {
        snprintf(c->pill, sizeof c->pill, "Update");
        c->tone = TONE_PLAIN;
    }
    if (s->state == GAME_READY && s->no_key[0]) {
        snprintf(c->pill, sizeof c->pill, "No sign-in");
        c->tone = TONE_WARN;
    }
    if (s->state == GAME_VERSION)
        snprintf(c->detail, sizeof c->detail, "%s is for version %s. Your game is %s. %s", s->patch.name, versions, g->version, s->newer ? "An update for it is there." : "Look for an update.");
    if (s->state == GAME_CHANGED)
        snprintf(c->detail, sizeof c->detail, "Files of %s were changed. An update puts them right.", s->patch.name);
    if (s->state == GAME_UNREADABLE) snprintf(c->detail, sizeof c->detail, "The app's record of its patch can't be read.");
    if (s->gone >= 0) {
        snprintf(c->pill, sizeof c->pill, "Withdrawn");
        c->tone = TONE_BAD;
        snprintf(c->detail, sizeof c->detail, "Infinity took %s back. %.120s", s->patch.name, A.items[s->gone].about);
    }
    server_line(c, s);
}

static int servers_here(const Status *s) { return strcmp(A.servers_id, s->patch.servers) ? 0 : A.nservers; }   // 0 while they are being fetched

static void fill_server(UiGame *c, int i, int row) {   // one of a game's servers. Row 0 is the automatic one, whichever that is
    const Status *s = &A.status[i];
    const char *identity = accounts_of(&s->patch);
    const int n = servers_here(s), at = row ? row - 1 : srv_automatic(A.servers, n, identity);
    const Server *t = at >= 0 && at < n ? &A.servers[at] : NULL;
    char host[SRV_ADDRESS] = "", far[24] = "";
    memset(c, 0, sizeof *c);
    c->signal = 1;
    if (t) {
        link_host(t->address, host, sizeof host);
        how_far(t->ms, far);
        c->signal = t->ms < 0 ? 1 : t->ms <= 60 ? 5 : t->ms <= 110 ? 4 : t->ms <= 180 ? 3 : 2;
    }
    if (!row) {
        snprintf(c->name, sizeof c->name, "Automatic");
        if (t) snprintf(c->detail, sizeof c->detail, t->official ? "The closest official one: %.100s%s" : "The closest one: %.100s%s", host, far);
        else snprintf(c->detail, sizeof c->detail, "The closest official one, looked for each time the app opens");
        if (!s->server.chosen) snprintf(c->pill, sizeof c->pill, "On");
        c->tone = TONE_GOOD;
        return;
    }
    if (!t) return;
    snprintf(c->name, sizeof c->name, "%s", t->name);
    if (t->unlisted) snprintf(c->detail, sizeof c->detail, "%.100s%s%s", host, far, A.servers_fresh ? "  \xC2\xB7  not in Infinity's directory now" : "");
    else
        snprintf(c->detail, sizeof c->detail, "%.100s%s  \xC2\xB7  %d of %d players%s%s%s", host, far, t->players, t->capacity, t->region[0] ? "  \xC2\xB7  " : "", t->region,
                 t->official ? "  \xC2\xB7  official" : "");
    c->dim = !srv_usable(t, identity);
    c->tone = c->dim ? TONE_WARN : t->ms == SRV_SILENT ? TONE_BAD : TONE_GOOD;
    snprintf(c->pill, sizeof c->pill, "%s", !strcmp(t->address, s->server.address) ? "In use" : c->dim ? "Own accounts" : t->ms == SRV_SILENT ? "No answer" : "");
}

static void fill_offer(UiGame *c, int i, int at) {   // one of a game's patches
    const SysGame *g = &A.games[i];
    const Status *s = &A.status[i];
    const int k = A.view[at];
    const ListItem *t = k == USED ? NULL : &A.items[k];
    if (k == USED || k == s->item) {
        char host[80];
        fill_card(c, i);
        link_host(s->link, host, sizeof host);
        snprintf(c->name, sizeof c->name, "%s", s->patch.name);
        if (s->state == GAME_READY && s->gone < 0) {
            if (!s->newer) snprintf(c->pill, sizeof c->pill, "On");
            snprintf(c->detail, sizeof c->detail, "Version %s%s%s", s->patch.version, t ? "  \xC2\xB7  by " : host[0] ? "  \xC2\xB7  from " : "", t ? t->developer : host);
        }
    } else {
        const int fits = patch_fits(&t->patch, g->version);
        memset(c, 0, sizeof *c);
        snprintf(c->name, sizeof c->name, "%s", t->patch.name);
        snprintf(c->detail, sizeof c->detail, "Version %s  \xC2\xB7  by %s", t->patch.version, t->developer);
        snprintf(c->pill, sizeof c->pill, "%s", fits ? "Off" : "For another version");
        c->tone = fits ? TONE_PLAIN : TONE_WARN;
    }
    if (!t) return;
    snprintf(c->key, sizeof c->key, "%s", t->picture);
    c->png = 1;
    c->icon = A.pictures[k].data;
    c->icon_size = A.pictures[k].size;
}

static void row(UiView *v, const char *name, const char *format, ...) {
    va_list list;
    if (v->nrows >= UI_ROWS) return;
    snprintf(v->rows[v->nrows].name, sizeof v->rows[0].name, "%s", name);
    va_start(list, format);
    vsnprintf(v->rows[v->nrows++].value, sizeof v->rows[0].value, format, list);
    va_end(list);
}

static void fill_page(UiView *v, int i) {   // the page of one game: which patch it uses, and whose
    const SysGame *g = &A.games[i];
    const Status *s = &A.status[i];
    char versions[180], print[24];
    snprintf(v->page_version, sizeof v->page_version, "Version %s", g->version);
    if (s->state == GAME_NONE) {
        snprintf(v->text, sizeof v->text, "%s\n\nIf somebody gave you the link of a patch, press A and type it in: the app gets the patch and puts it in place.",
                 A.list == LIST_FRESH ? "Infinity has no patch for this game yet." : A.list == LIST_TOO_NEW ? "Infinity's patches need a newer version of this app." :
                 "Infinity's patches can't be loaded right now.");
        return;
    }
    if (s->state == GAME_UNREADABLE) {
        snprintf(v->text, sizeof v->text, "The app's record of this game's patch can't be read, so the app doesn't touch it. The SD card may be damaged. Check it on a PC.");
        return;
    }
    patch_versions(&s->patch, versions, sizeof versions);
    const char *newer = s->item >= 0 && strcmp(A.items[s->item].patch.hash, s->patch.hash) ? A.items[s->item].patch.version : "";
    row(v, "Patch", "%s %s%s%s%s", s->patch.name, s->patch.version, newer[0] ? "  \xC2\xB7  version " : "", newer, !newer[0] ? "" : s->newer ? " is there" : " needs another game version");
    const ListItem *of = s->item >= 0 ? &A.items[s->item] : NULL;
    if (s->patch.app[0]) row(v, "From", "Infinity's list%s%s%s", of ? ", by " : "", of ? of->developer : "", !of ? "" : of->verified ? "  \xC2\xB7  trusted developer" : "  \xC2\xB7  community mod");
    else row(v, "Link", "%s", s->link[0] ? s->link : "Not known. Press A to give it one.");
    char host[SRV_ADDRESS], far[24];
    srv_place(s->server.address, host, sizeof host, NULL);
    if (s->patch.servers[0] && host[0])
        row(v, "Server", "%s  \xC2\xB7  %s%s  \xC2\xB7  %s", host, s->server.name, how_far(s->server_ms, far), s->server.chosen ? "your choice" : "automatic");
    else if (s->patch.servers[0]) row(v, "Server", "Not known yet. Infinity's directory can't be reached.");
    else if (s->patch.login) row(v, "Server", "Built into the patch");
    row(v, "Made for", versions[0] ? "Version %s" : "Not known", versions);
    row(v, "Signed by", patch_print(&s->patch, print) ? "Key %s" : "Nobody%s", print);
    if (s->no_key[0]) row(v, "Account", "%s", s->no_key);
    else row(v, "Account", s->patch.login ? "Plays as you, with a key for this patch alone" : "Doesn't use your account");
    row(v, "SHA-256", "%s", s->patch.hash);
    v->rows[v->nrows - 1].small = 1;
}

static void fill_offer_page(UiView *v, int k) {   // the page of a patch that the game doesn't use
    const ListItem *t = &A.items[k];
    const SysGame *g = &A.games[current()];
    const int fits = patch_fits(&t->patch, g->version);
    char versions[180], host[80], owner[64];
    patch_versions(&t->patch, versions, sizeof versions);
    link_host(t->link, host, sizeof host);
    snprintf(v->page_version, sizeof v->page_version, "By %s%s", t->developer, t->verified ? "  \xC2\xB7  trusted developer" : "  \xC2\xB7  community mod");
    if (t->about[0]) snprintf(v->text, sizeof v->text, "%s says: %s", t->developer[0] ? t->developer : "Its developer", t->about);   // nobody read it before
    row(v, "For", "%s", g->name);
    if (link_owner(t->link, owner, sizeof owner) && strcasecmp(owner, t->developer)) row(v, "Made by", "%s on %s", owner, host);
    row(v, "Made for", "Version %s", versions);
    if (t->size < 1000000) row(v, "Version", "%s  \xC2\xB7  %d KB from %s", t->patch.version, (int)((t->size + 999) / 1000), host);
    else row(v, "Version", "%s  \xC2\xB7  %d MB from %s", t->patch.version, (int)((t->size + 999999) / 1000000), host);
    row(v, "Account", t->patch.login ? "Plays as you, with a key for this patch alone" : "Doesn't use your account");
    v->notice_tone = TONE_WARN;
    if (!fits) snprintf(v->notice, sizeof v->notice, "Your game is version %s, so this patch doesn't fit it.", g->version);
    else if (own_system()) snprintf(v->notice, sizeof v->notice, "Patches are only installed on an emuMMC.");
    else v->notice[0] = 0;
    hint(v, 'B', "Back");
    if (!A.working && fits && !own_system()) hint(v, 'A', "Turn on");
}

static int fill_rows(int n, int at, void (*fill)(UiGame *c, int i, int row)) {   // the cards around the selected one: the list may be long. 0 when there is no room for them
    if (n > A.noffers) {
        UiGame *more = realloc(A.offers, (size_t)n * sizeof *more);
        if (!more) return 0;
        memset(more + A.noffers, 0, (size_t)(n - A.noffers) * sizeof *more);
        A.offers = more, A.noffers = n;
    }
    for (int k = at < 8 ? 0 : at - 8; k < at + 8 && k < n; k++) fill(&A.offers[k], current(), k);
    return n;
}

static int try_again(void) { return A.no_login || A.no_server || A.list == LIST_NONE || A.list == LIST_OLD; }

static int has_server(const Status *s) { return s->state != GAME_NONE && s->state != GAME_UNREADABLE && s->patch.servers[0]; }

static void build(UiView *v) {   // with the lock
    memset(v, 0, sizeof *v);
    snprintf(v->system, sizeof v->system, "Firmware %s  \xC2\xB7  %s  \xC2\xB7  %s%s", A.info.firmware, A.info.atmosphere,
             A.info.emummc ? "emuMMC" : "console's own system",
#ifdef INF_TEST_BUILD
             "  \xC2\xB7  test build");
#else
             "");
#endif
    snprintf(v->account, sizeof v->account, "%s", A.account.name);
    snprintf(v->notice, sizeof v->notice, "%s", A.notice);
    v->notice_tone = A.tone;
    snprintf(v->busy, sizeof v->busy, "%s", A.busy);
    v->percent = A.percent;
    if (A.phase == PHASE_START) {
        v->screen = UI_BUSY;
    } else if (A.phase == PHASE_OUT) {
        v->screen = A.working ? UI_BUSY : UI_WELCOME;
        hint(v, '+', "Exit");
#ifdef INF_TEST_BUILD
        hint(v, '-', "Test without signing in");
#endif
        hint(v, 'A', "Sign in");
    } else if (A.phase == PHASE_SIGNING) {
        const int shown = A.sign.step == SIGN_WAITING || A.sign.step == SIGN_CONFIRMING;
        v->screen = shown ? UI_CODE : UI_BUSY;
        snprintf(v->busy, sizeof v->busy, "%s", shown ? "" : A.sign.step == SIGN_CHOOSING ? "Pick your gamertag" : "Talking to Infinity");
        v->percent = -1;
        snprintf(v->code, sizeof v->code, "%s", A.sign.code);
        snprintf(v->url, sizeof v->url, "%s", A.sign.url);
        v->seconds = A.sign.seconds;
        v->confirming = A.sign.step == SIGN_CONFIRMING;
        hint(v, 'B', "Cancel");
    } else {
        const Status *s = A.ngames ? &A.status[A.order[A.selected]] : NULL;
        const int page = A.place == ON_GAME && s, list = s && (A.place == ON_LIST || A.place == ON_ITEM);
        v->screen = page || (list && A.place == ON_ITEM) ? UI_GAME : UI_GAMES;
        if (s && A.place == ON_SERVERS) {
            const int here = servers_here(s), fresh = A.servers_fresh && !strcmp(A.servers_id, s->patch.servers);
            int listed = here;
            for (int k = 0; k < here; k++) listed -= A.servers[k].unlisted;
            v->selected = A.server_at < 0 ? 0 : A.server_at;
            v->ngames = fill_rows(here + 1, v->selected, fill_server);
            v->games = A.offers;
            snprintf(v->heading, sizeof v->heading, "Servers for %s", A.games[current()].name);
            v->notice_tone = fresh ? TONE_PLAIN : TONE_WARN;
            if (A.working) v->notice[0] = 0;
            else snprintf(v->notice, sizeof v->notice, !fresh ? "The servers can't be loaded right now" : !listed ? "No server is there right now" : listed == 1 ? "%d server" : "%d servers", listed);
            hint(v, 'B', "Back");
            if (!A.working) {
                hint(v, 'X', "Look again");
                hint(v, 'A', "Use it");
            }
        } else if (list) {
            v->ngames = fill_rows(A.nview, A.picked, fill_offer);
            v->games = A.offers;
            v->selected = A.picked;
            snprintf(v->heading, sizeof v->heading, "Patches for %s", A.games[current()].name);
        } else {
            for (int i = 0; i < A.ngames; i++) fill_card(&A.cards[i], A.order[i]);
            v->games = A.cards;
            v->ngames = A.ngames;
            v->selected = A.selected;
            snprintf(v->heading, sizeof v->heading, "Your games");
            snprintf(v->empty, sizeof v->empty, "No games found on this system.");
        }
        if (s && A.place == ON_SERVERS) {   // all said above
        } else if (list && A.place == ON_ITEM) {
            if (v->ngames && A.view[A.picked] != USED) fill_offer_page(v, A.view[A.picked]);
        } else if (list) {
            if (!A.news) {
                v->notice_tone = TONE_WARN;
                snprintf(v->notice, sizeof v->notice, "%s", A.list == LIST_FRESH ? "" : A.list == LIST_TOO_NEW ? "The app needs an update" : "Infinity can't be reached");
            }
            hint(v, 'B', "Back");
            if (!A.working) {
                hint(v, 'Y', "Add by link");
                if (A.nview) hint(v, 'A', "Open");
            }
        } else if (page) {
            fill_page(v, A.order[A.selected]);
            if (!A.news) v->notice[0] = 0;
            if (!A.news && s->gone >= 0) {
                snprintf(v->notice, sizeof v->notice, "Infinity took it back: %.200s", A.items[s->gone].about);
                v->notice_tone = TONE_BAD;
            }
            hint(v, 'B', "Back");
            if (!A.working && s->state != GAME_UNREADABLE) {
                const int linked = s->link[0] || s->patch.app[0];
                if (s->state != GAME_NONE) hint(v, 'X', s->patch.app[0] ? "Turn off" : "Remove");
                if (s->state != GAME_NONE && linked && !has_list(s)) hint(v, 'Y', "Use another link");
                if (has_server(s)) hint(v, 'R', "Server");
                hint(v, 'A', s->state == GAME_NONE ? "Add by link" : linked ? "Update" : "Give it a link");
            }
        } else if (!A.working) {
            hint(v, '+', "Exit");
            if (A.account.name[0]) hint(v, '-', "Sign out");
            if (s) hint(v, 'Y', "Add by link");
            if (try_again()) hint(v, 'X', "Try again");
            if (s && has_server(s)) hint(v, 'R', "Server");
            if (s) hint(v, 'A', "Open");
        }
    }
    if (A.ask == ASK_TELL) question(v, A.ask_title, "OK", "", "%s", A.ask_text);
    if (A.ask == ASK_COMMUNITY) question(v, "This is a community mod", "Install at my own risk", "Cancel", "%s", A.ask_text);
    if (A.ask == ASK_REMOVE) {
        const int listed = A.status[A.asked].patch.app[0] != 0;
        question(v, listed ? "Turn this patch off?" : "Remove this patch?", listed ? "Turn off" : "Remove", "Cancel",
                 "%s goes back to how it was before: the app deletes the files it installed, and puts back yours if it had moved any. "
                 "Your saves aren't touched. %s", A.games[A.asked].name,
                 listed ? "You can turn it on again at any time." : "The app remembers the link, so you can add the patch again.");
    }
    if (A.ask == ASK_REPLACE)
        question(v, "Another mod is in the way", "Replace it", "Cancel",
                 "%s already has a file where the patch puts its own:\n%s\nThe app can move it to a safe place and use the patch's. "
                 "Removing the patch later puts it back.", A.games[A.found.game].name, A.found.in_the_way);
    if (A.ask == ASK_SIGN_OUT)
        question(v, "Sign out of Infinity?", "Sign out", "Cancel",
                 "This console's key is ended and deleted from the SD card. The patches stay, but the games won't get online until you sign in again.");
    if (A.ask == ASK_USE) {
        const Found *f = &A.found;
        const Status *now = &A.status[f->game];
        const int gone = list_gone(A.items, A.nitems, &f->patch);
        char host[100], old_host[80], print[24], more[600] = "";
        size_t n = 0;
        link_host(f->link, host, sizeof host);
        link_host(now->link, old_host, sizeof old_host);
        const int has = now->state != GAME_NONE;
        if (has && !f->update)
            n += (size_t)snprintf(more + n, sizeof more - n, "It takes the place of %s %s%s%s.\n", now->patch.name, now->patch.version, old_host[0] ? " from " : "", old_host);
        if (f->update && upd_semver_older(f->patch.version, now->patch.version))
            n += (size_t)snprintf(more + n, sizeof more - n, "It is older than yours, which is %s.\n", now->patch.version);
        if (gone >= 0) n += (size_t)snprintf(more + n, sizeof more - n, "Infinity took this file back: %.200s\n", A.items[gone].about);
        if (f->patch.login && f->by[0]) snprintf(more + n, sizeof more - n, "It plays as you, with a key for this patch alone.\n");
        else if (f->patch.login) snprintf(more + n, sizeof more - n, "It isn't from Infinity's list, so it only signs in the app's developer and testers.\n");
        if (f->by[0]) snprintf(host, sizeof host, "%.60s, on Infinity's list", f->by);
        question(v, f->update ? "Use this version?" : has ? "Use this patch instead?" : f->by[0] ? "Turn this patch on?" : "Add this patch?",
                 f->update || has ? "Use it" : f->by[0] ? "Turn on" : "Add it", "Cancel",
                 "%s %s\nFor %s\n%s %s\n%s%s\n\n%sA patch's code runs inside your game. %s",
                 f->patch.name, f->patch.version, A.games[f->game].name, f->by[0] ? "By" : "From", host,
                 patch_print(&f->patch, print) ? "Signed with key " : "Nobody signed it", print, more, f->by[0] ? "Only use patches from people you trust." : AT_OWN_RISK);
    }
}

static void answer(int yes) {   // with the lock
    const Ask ask = A.ask;
    if (yes && A.working && ask != ASK_TELL) return;   // the job that asks is just ending: the question stays
    A.ask = ASK_NONE;
    if (!yes && (ask == ASK_USE || ask == ASK_REPLACE)) drop_zip();
    if (!yes) return;
    if (ask == ASK_COMMUNITY) start_job(JOB_AGREED, 0);
    if (ask == ASK_USE) start_job(JOB_INSTALL, 0);
    if (ask == ASK_REPLACE) start_job(JOB_REPLACE, 0);
    if (ask == ASK_REMOVE) start_job(JOB_REMOVE, A.asked);
    if (ask == ASK_SIGN_OUT) start_job(JOB_SIGN_OUT, 0);
}
// Without the lock: the keyboard stops this thread until the player is done. It starts with the link that was typed last if it
// didn't work out, or with the one this game had.
static void ask_link(int i) {   // i: the game that is on the screen, -1 for none
    char text[LINK_SIZE] = "", link[LINK_SIZE];
    LOCK;
    snprintf(text, sizeof text, "%s", A.typed[0] ? A.typed : i >= 0 && A.place != ON_GAMES && !A.status[i].patch.app[0] ? A.status[i].link : "");
    UNLOCK;
    if (!text[0] && (i < 0 || !inst_old_link(A.games[i].title, text))) snprintf(text, sizeof text, "%s", INF_LINK_START);
    if (!sys_keyboard("The patch's link", text, text, sizeof text)) return;
    const int ok = link_read(text, link);
    LOCK;
    snprintf(A.typed, sizeof A.typed, "%s", ok ? link : text);
    if (ok) start_job(JOB_ADD, 0);
    UNLOCK;
    if (!ok) announce("That link can't be used", "A patch's link starts with https:// and leads to a zip file.\n%s", text);
}

static void pick_name(void) {
    char name[64], title[300];
    LOCK;
    A.choosing = 2;
    snprintf(title, sizeof title, "%s", A.sign.error[0] ? A.sign.error : "Your gamertag on Infinity");
    snprintf(name, sizeof name, "%s", A.sign.suggested);
    UNLOCK;
    const int ok = sys_keyboard(title, name, name, sizeof name);
    LOCK;
    snprintf(A.name, sizeof A.name, "%s", name);
    A.chosen = ok ? 1 : -1;
    SDL_CondBroadcast(A.wake);
    UNLOCK;
}

static void open_servers(int i) {   // with the lock
    const Status *s = &A.status[i];
    if (s->state == GAME_NONE || s->state == GAME_UNREADABLE) return;
    if (!s->patch.servers[0]) {
        announce("There is nothing to choose", "%s doesn't let players choose a server: the one it plays on is built into it. An update of the patch may change that.", s->patch.name);
        return;
    }
    A.back = A.place;
    A.place = ON_SERVERS;
    A.server_at = -1;
    A.news = 0;
    start_job(JOB_SERVERS, i);
}

static void use_server(int i) {   // with the lock: the row on the screen
    const Status *s = &A.status[i];
    const int row = A.server_at < 0 ? 0 : A.server_at;
    if (row > servers_here(s)) return;
    if (row && !srv_usable(&A.servers[row - 1], accounts_of(&s->patch))) {
        announce("This server has accounts of its own", "%s plays with your Infinity account, which %s doesn't take.", s->patch.name, A.servers[row - 1].name);
        return;
    }
    snprintf(A.pick, sizeof A.pick, "%s", row ? A.servers[row - 1].address : "");
    start_job(JOB_PICK, i);
}

int app_frame(unsigned keys, uint32_t ms) {
    static UiView v;   // about 14 KB
    int leave = 0, type = 0, name;
    LOCK;
    const int free_ = !A.working, i = A.ngames ? A.order[A.selected] : 0;
    if (A.ask != ASK_NONE) {
        if (keys & KEY_A) answer(1);
        else if (keys & KEY_B) answer(0);
    } else if (A.phase == PHASE_SIGNING) {
        if (keys & KEY_B) {
            A.cancel = 1;
            SDL_CondBroadcast(A.wake);
        }
    } else if (A.phase == PHASE_OUT && free_) {
        if (keys & KEY_A) {
            memset(&A.sign, 0, sizeof A.sign);
            A.phase = PHASE_SIGNING;
            start_job(JOB_SIGN_IN, 0);
        }
#ifdef INF_TEST_BUILD
        if (keys & KEY_MINUS) {
            A.phase = PHASE_IN;
            start_job(JOB_LOOK, 0);
        }
#endif
    } else if (A.phase == PHASE_IN && A.place == ON_SERVERS) {
        if (keys & (KEY_UP | KEY_DOWN) && A.server_at < 0) A.server_at = 0;
        if (keys & KEY_UP && A.server_at > 0) A.server_at--;
        if (keys & KEY_DOWN && A.server_at < servers_here(&A.status[i])) A.server_at++;
        if (keys & KEY_B) {
            A.place = A.back;
            A.news = 0;
            if (A.place == ON_GAMES && free_) summary();
        } else if (free_ && keys & KEY_X) {
            A.servers_fresh = 0;
            start_job(JOB_SERVERS, i);
        } else if (free_ && keys & KEY_A) {
            use_server(i);
        }
    } else if (A.phase == PHASE_IN && A.place == ON_ITEM && A.nview && A.view[A.picked] != USED) {
        const ListItem *t = &A.items[A.view[A.picked]];
        if (keys & KEY_B) {
            A.place = ON_LIST;
            A.news = 0;
        } else if (free_ && !own_system() && keys & KEY_A && patch_fits(&t->patch, A.games[i].version)) {
            memcpy(A.app, t->patch.app, sizeof A.app);
            memcpy(A.app_title, t->patch.title, sizeof A.app_title);
            start_job(JOB_TURN_ON, 0);
        }
    } else if (A.phase == PHASE_IN && (A.place == ON_LIST || A.place == ON_ITEM)) {
        if (keys & KEY_UP && A.picked > 0) A.picked--;
        if (keys & KEY_DOWN && A.picked < A.nview - 1) A.picked++;
        if (keys & (KEY_UP | KEY_DOWN)) SDL_CondBroadcast(A.wake);   // for the pictures
        if (keys & KEY_B) {
            A.place = ON_GAMES;
            A.news = 0;
            if (free_) summary();
        } else if (free_ && keys & KEY_Y) {
            type = 1;
        } else if (keys & KEY_A && A.nview) {
            const int k = A.view[A.picked];
            A.place = k == USED || k == A.status[i].item ? ON_GAME : ON_ITEM;
            A.news = 0;
        }
    } else if (A.phase == PHASE_IN && A.place == ON_GAME && A.ngames) {
        const Status *s = &A.status[i];
        const int has = s->state != GAME_NONE, usable = free_ && s->state != GAME_UNREADABLE, linked = s->link[0] || s->patch.app[0];
        if (keys & KEY_B) {
            if (has_list(s)) {
                open_game();
            } else {
                A.place = ON_GAMES;
                if (free_) summary();
            }
        } else if (usable && keys & KEY_A) {
            if (has && linked) start_job(JOB_UPDATE, i);
            else type = 1;
        } else if (usable && has && linked && !has_list(s) && keys & KEY_Y) {
            type = 1;
        } else if (usable && has && keys & KEY_X) {
            A.asked = i;
            A.ask = ASK_REMOVE;
        } else if (free_ && keys & (KEY_L | KEY_R)) {
            open_servers(i);
        }
    } else if (A.phase == PHASE_IN) {
        if (keys & KEY_UP && A.selected > 0) A.selected--;
        if (keys & KEY_DOWN && A.selected < A.ngames - 1) A.selected++;
        if (free_ && keys & KEY_MINUS && A.account.name[0]) A.ask = ASK_SIGN_OUT;
        else if (free_ && try_again() && keys & KEY_X) start_job(JOB_LIST, 0);
        else if (free_ && A.ngames && keys & KEY_Y) type = 1;
        else if (free_ && A.ngames && keys & (KEY_L | KEY_R)) open_servers(i);
        else if (free_ && A.ngames && keys & KEY_A) open_game();
    }
    if (keys & KEY_PLUS && A.phase != PHASE_SIGNING && !A.working) leave = 1;
    name = A.choosing == 1;
    const int about = A.ngames ? i : -1;
    build(&v);
    UNLOCK;
    ui_draw(&v, ms);
    if (type) ask_link(about);
    if (name) pick_name();
    return !leave;
}

int app_idle(void) {
    LOCK;
    const int idle = !A.working && A.job == JOB_NONE && next_picture() < 0;
    UNLOCK;
    return idle;
}

int app_start(void) {
    memset(&A, 0, sizeof A);
    inst_set_root(sys_root());
    A.lock = SDL_CreateMutex();
    A.wake = SDL_CreateCond();
    A.games = calloc(SYS_GAMES, sizeof *A.games);
    A.cards = calloc(SYS_GAMES, sizeof *A.cards);
    if (!A.lock || !A.wake || !A.games || !A.cards) return 0;
    LOCK;
    start_job(JOB_START, 0);
    UNLOCK;
    A.thread = SDL_CreateThreadWithStackSize(work, "infinity", 512 * 1024, NULL);
    return A.thread != NULL;
}

void app_stop(void) {
    LOCK;
    A.stop = 1;
    SDL_CondBroadcast(A.wake);
    UNLOCK;
    SDL_WaitThread(A.thread, NULL);
    for (int i = 0; i < A.ngames; i++) free(A.games[i].icon);
    for (int k = 0; k < A.nitems; k++) {
        for (int o = k + 1; o < A.nitems; o++)
            if (A.pictures[o].data == A.pictures[k].data) A.pictures[o].data = NULL;   // an app's patches for two games have one picture
        free(A.pictures[k].data);
    }
    free(A.games), free(A.cards), free(A.offers);
    free(A.items), free(A.pictures), free(A.view), free(A.servers);
    memset(&A.account, 0, sizeof A.account);
}
