// SPDX-License-Identifier: AGPL-3.0-or-later
// Sign-in with a QR code, and the one thing it leaves on the card: a play key.
//
// A play key can play as the player and nothing else: it can't rename or delete the account. The PIN or device key that some
// servers answer with is stronger. The app trades it for a play key at once and never writes it down. A server that has no play
// keys gets no sign-in from this app. Only a test build may be told to keep the device key of such a server (keep_device_key).
#ifndef INF_ACCOUNT_H
#define INF_ACCOUNT_H

#include <stddef.h>

#ifndef INF_SITE
#define INF_SITE "infinitymp.dev"   // where players look after their account
#endif

typedef struct {
    char name[64];      // the gamertag, as the server spells it
    char key[128];      // the play key (or, in a test build, the device key: see keep_device_key)
    char uid[33];       // the account's id, "" until account_uid asked for it
} Account;

// config/infinity/accounts.dat, in the format Infinity's PC mods share (mod-core/src/online/store.h).
int account_load(const char *origin, Account *a);         // 1 signed in, 0 not, -1 the file can't be read
int account_save(const char *origin, const Account *a);
int account_forget(const char *origin);                  // the accounts on other networks stay
int account_same_server(const char *a, const char *b);   // two origins whose accounts are the same: Infinity's has an older name too
// Games know a player by the account's id. Asks the server once, and saves it. 1 when a->uid is there.
int account_uid(const char *origin, Account *a);
// Whether the server still takes this console's key. Its player can end it on Infinity's site, and may have to agree to something there first.
typedef enum { ACCOUNT_SILENT, ACCOUNT_GOOD, ACCOUNT_REFUSED } AccountSays;   // SILENT: no answer, or an error that may pass
AccountSays account_check(const char *origin, const Account *a, char *why, size_t cap);   // why: only when it is refused, for the player
// What a game's patch reads (docs/patches.md, "The sign-in"): 0 when something is missing or doesn't fit.
int account_login(const Account *a, char *out, size_t cap);

// A key that plays one app alone, for a patch: that is somebody else's code and never gets the player's own key. The server ends the
// one that the app had here before. testing: for a patch that isn't from Infinity's list. Then the server gives one only to the app's
// developer and its testers. Without a key there is the reason in `why`.
typedef enum {
    KEY_FAILED,    // no answer, or an error that may pass
    KEY_OK,
    KEY_REFUSED,   // the server said no
} AppKey;
AppKey account_app_key(const char *origin, const Account *a, const char *app, int testing, char key[128], char *why, size_t cap);

typedef enum { SIGN_STARTING, SIGN_WAITING, SIGN_CONFIRMING, SIGN_CHOOSING, SIGN_DONE, SIGN_FAILED } SignStep;

typedef struct {
    // Set by sign_in, on its own thread. `changed` is called after each change, with the lock of whoever shows it.
    SignStep step;
    char code[20], url[300];
    int seconds;            // the code is good for
    char suggested[64];     // SIGN_CHOOSING: a gamertag for a new player
    char error[240];        // SIGN_FAILED, or why the last gamertag was refused
    char pin[16];           // SIGN_DONE of a new player on a server without apps: shown once, saved nowhere
    Account account;        // SIGN_DONE
} SignState;

typedef struct {
    const char *origin;     // https://...
    const char *app_key;    // the console app's public key at that server, "" when it has none
    int keep_device_key;    // a server without play keys: keep the strong key instead of refusing. Never in a release
    void (*changed)(const SignState *s, void *user);
    int (*choose)(const char *suggested, const char *error, char name[64], void *user);   // 0: the player gave up
    int (*wait)(int ms, void *user);                                                      // 0: the player gave up
    void *user;
} SignCalls;

// Runs until the player is signed in, gives up, or it fails. 1 signed in and saved.
int sign_in(const SignCalls *c);
// Ends the key at the server, then forgets it. 0: the server couldn't be told, and the key still works there. Forgotten either way.
int sign_out(const char *origin);

#endif
