// SPDX-License-Identifier: AGPL-3.0-or-later
#include "account.h"

#include "fsx.h"
#include "install.h"
#include "online/nx_json.h"
#include "plat_http.h"
#include "updater/upd_crypto.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum { ANSWER = 4096, TIMEOUT = 15000 };

// ---- the file
static int file_path(char out[FSX_PATH]) { return inst_path(out, FSX_PATH, "config/infinity/accounts.dat"); }

// The place of an origin in the shared file: mod-core's store_key. The Identity Provider's accounts are kept under the name
// it had first (mod-core's kSameIdp), so both names lead to the same account.
static void origin_key(const char *origin, char out[17]) {
    uint64_t h = 14695981039346656037ull;
    if (!strcasecmp(origin, "https://id.infinitymp.dev")) origin = "https://id.anarqz.dev";
    for (const char *p = origin; *p; p++) h = (h ^ (uint64_t)(unsigned char)tolower((unsigned char)*p)) * 1099511628211ull;
    snprintf(out, 17, "%016llx", (unsigned long long)h);
}

int account_same_server(const char *a, const char *b) {
    char x[17], y[17];
    origin_key(a, x), origin_key(b, y);
    return !strcmp(x, y);
}

static int hex_run(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!isxdigit((unsigned char)s[i])) return 0;
    return 1;
}

static int is_key(const char *s) {   // d.<8 hex>.<32 hex>
    return strlen(s) == 43 && !strncmp(s, "d.", 2) && hex_run(s + 2, 8) && s[10] == '.' && hex_run(s + 11, 32);
}

static int is_uid(const char *s) { return strlen(s) == 32 && strspn(s, "0123456789abcdef") == 32; }

static int is_name(const char *s) {
    if (!*s) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < ' ' || *s == 127) return 0;
    return 1;
}

int account_load(const char *origin, Account *a) {
    char path[FSX_PATH], key[17], want[40];
    memset(a, 0, sizeof *a);
    if (!file_path(path)) return -1;
    char *text = fsx_state_read(path, 64 * 1024);
    if (!text) return fsx_kind(path) ? -1 : 0;
    if (strncmp(text, "v=1\n", 4)) {
        free(text);
        return -1;
    }
    origin_key(origin, key);
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        snprintf(want, sizeof want, "acct.%s.name=", key);
        if (!strncmp(line, want, strlen(want))) snprintf(a->name, sizeof a->name, "%s", line + strlen(want));
        snprintf(want, sizeof want, "acct.%s.pin=", key);
        if (!strncmp(line, want, strlen(want))) snprintf(a->key, sizeof a->key, "%s", line + strlen(want));
        snprintf(want, sizeof want, "acct.%s.uid=", key);
        if (!strncmp(line, want, strlen(want)) && is_uid(line + strlen(want))) strcpy(a->uid, line + strlen(want));
    }
    free(text);
    if (is_name(a->name) && is_key(a->key)) return 1;
    memset(a, 0, sizeof *a);
    return 0;
}

// The file's lines about the accounts on other networks (a test build has a network of its own), "" without any.
static char *others(const char *path, const char *origin) {
    char key[17], own[32];
    char *text = fsx_state_read(path, 64 * 1024), *kept = calloc(1, (text ? strlen(text) : 0) + 2);
    origin_key(origin, key);
    snprintf(own, sizeof own, "acct.%s.", key);
    if (text && kept && !strncmp(text, "v=1\n", 4))
        for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n"))
            if (!strncmp(line, "acct.", 5) && strncmp(line, own, strlen(own))) strcat(strcat(kept, line), "\n");
    if (text) memset(text, 0, strlen(text));
    free(text);
    return kept;
}

int account_save(const char *origin, const Account *a) {
    char path[FSX_PATH], key[17], text[1400], uid[80] = "";
    if (!is_name(a->name) || !is_key(a->key) || !file_path(path)) return 0;
    origin_key(origin, key);
    if (is_uid(a->uid)) snprintf(uid, sizeof uid, "acct.%s.uid=%s\n", key, a->uid);
    const int n = snprintf(text, sizeof text,
                           "v=1\nrev=1\nacct.%s.origin=%s\nacct.%s.identity=1\nacct.%s.name=%s\nacct.%s.pin=%s\nacct.%s.discord=1\n"
                           "acct.%s.updated=%lld\n%s",
                           key, origin, key, key, a->name, key, a->key, key, key, (long long)time(NULL), uid);
    if (n <= 0 || (size_t)n >= sizeof text) return 0;
    char *rest = others(path, origin), *whole = rest ? malloc((size_t)n + strlen(rest) + 1) : NULL;
    if (whole) strcat(strcpy(whole, text), rest);
    const int ok = whole && fsx_state_write(path, whole);
    free(whole);
    free(rest);
    return ok;
}

int account_forget(const char *origin) {
    char path[FSX_PATH];
    if (!file_path(path)) return 0;
    char *rest = others(path, origin), *whole = rest && *rest ? malloc(strlen(rest) + 16) : NULL;
    // Without memory for the rest, everything goes: a key must never stay after its sign-out.
    const int ok = whole ? fsx_state_write(path, strcat(strcpy(whole, "v=1\nrev=1\n"), rest)) : fsx_state_remove(path);
    free(whole);
    free(rest);
    return ok;
}

// ---- the server
typedef struct {
    const SignCalls *c;
    int no_play_keys;
    SignState s;
    char answer[ANSWER];
} Run;

static int request(const char *method, const char *origin, const char *path, const char *bearer, const char *json, char *out) {
    char url[400];
    out[0] = 0;
    if ((size_t)snprintf(url, sizeof url, "%s/identity/v1/%s", origin, path) >= sizeof url) return 0;
    return plat_http(method, url, bearer, json, out, ANSWER, TIMEOUT).status;
}

static void step(Run *r, SignStep to) {
    r->s.step = to;
    r->c->changed(&r->s, r->c->user);
}

static int fail(Run *r, const char *text) {
    snprintf(r->s.error, sizeof r->s.error, "%s", text);
    step(r, SIGN_FAILED);
    return 0;
}

// The server's own sentence when it has one; it is written for players.
static const char *server_error(const char *body, const char *field, int status, char *out, size_t cap) {
    const char *top = nxj_value(body), *e = field ? nxj_get(top, field) : top;
    if (nxj_text(nxj_get(e, "message"), out, cap) && out[0]) return out;
    if (!status) snprintf(out, cap, "Infinity didn't answer. Check the console's internet connection, date and time.");
    else snprintf(out, cap, "Infinity answered with an error (%d). Try again later.", status);
    return out;
}

// Signs in with the strong secret for a moment, takes a play key, and signs out again.
static int trade(Run *r, const char *name, const char *secret, char *key, size_t cap, char *why, size_t why_cap) {
    char body[400], quoted[160], token[512] = "";
    const char *origin = r->c->origin;
    if (!nxj_escape(name, quoted, sizeof quoted)) return 0;
    snprintf(body, sizeof body, "{\"name\":\"%s\",\"pin\":\"%s\"}", quoted, secret);
    int status = request("POST", origin, "presence", NULL, body, r->answer);
    memset(body, 0, sizeof body);
    if (status < 200 || status > 299 || !nxj_str(nxj_get(nxj_value(r->answer), "token"), token, sizeof token)) {
        server_error(r->answer, "error", status, why, why_cap);
        return 0;
    }
    status = request("POST", origin, "play-keys", token, "{}", r->answer);
    const int ok = status == 201 && nxj_str(nxj_get(nxj_value(r->answer), "key"), key, cap) && is_key(key);
    if (!ok) {
        server_error(r->answer, "error", status, why, why_cap);
        // This console's own key would stay on the account otherwise, unused. "d.<id>.<rest>": the id names the device.
        char path[40];
        snprintf(path, sizeof path, "devices/%.8s", secret + 2);
        if (is_key(secret)) request("DELETE", origin, path, token, NULL, r->answer);
    }
    request("DELETE", origin, "presence", token, NULL, r->answer);
    memset(token, 0, sizeof token);
    return ok;
}

static int finished(Run *r, const char *v) {
    char secret[128] = "", why[240];
    Account *a = &r->s.account;
    if (!nxj_str(nxj_get(v, "name"), a->name, sizeof a->name) || !is_name(a->name)) return fail(r, "The server's answer makes no sense.");
    const int direct = nxj_str(nxj_get(v, "playKey"), a->key, sizeof a->key) && is_key(a->key);
    if (!direct) {
        const int pin = nxj_str(nxj_get(v, "pin"), r->s.pin, sizeof r->s.pin) && r->s.pin[0];
        if (pin) snprintf(secret, sizeof secret, "%s", r->s.pin);
        else if (!nxj_str(nxj_get(v, "deviceKey"), secret, sizeof secret) || !is_key(secret))
            return fail(r, "The server's answer makes no sense.");
        if (r->no_play_keys && pin) {
            // Only a PIN, which this app never keeps. Signing in once more gives this console a key of its own.
            snprintf(why, sizeof why, "Your account %s is made. Its PIN is %s: write it down. Then sign in again.", a->name, secret);
            memset(secret, 0, sizeof secret);
            return fail(r, why);
        }
        if (r->no_play_keys) snprintf(a->key, sizeof a->key, "%s", secret);
        const int ok = r->no_play_keys || trade(r, a->name, secret, a->key, sizeof a->key, why, sizeof why);
        memset(secret, 0, sizeof secret);
        if (!ok) return fail(r, why);
    }
    memset(r->answer, 0, sizeof r->answer);
    // The server says it only once, so it is saved before anything else happens.
    if (!account_save(r->c->origin, a)) return fail(r, "The SD card can't be written, so the sign-in wasn't kept.");
    step(r, SIGN_DONE);
    return 1;
}

static int choose(Run *r, const char *token, const char *v) {
    char name[64], quoted[160], body[400];
    if (!nxj_str(nxj_get(v, "suggested"), r->s.suggested, sizeof r->s.suggested)) r->s.suggested[0] = 0;
    r->s.error[0] = 0;
    for (;;) {
        step(r, SIGN_CHOOSING);
        if (!r->c->choose(r->s.suggested, r->s.error, name, r->c->user)) return fail(r, "");
        if (!is_name(name) || !nxj_escape(name, quoted, sizeof quoted)) continue;
        snprintf(body, sizeof body, "{\"pollToken\":\"%s\",\"name\":\"%s\"}", token, quoted);
        const int status = request("POST", r->c->origin, "discord/oauth/finish", NULL, body, r->answer);
        if (status == 200) return finished(r, nxj_value(r->answer));
        server_error(r->answer, "error", status, r->s.error, sizeof r->s.error);
        if (status == 404) return fail(r, "The code ran out. Start again.");
        snprintf(r->s.suggested, sizeof r->s.suggested, "%s", name);
    }
}

static int run(Run *r) {
    const SignCalls *c = r->c;
    char token[100], body[200], why[240], state[16];
    int64_t expires = 600, interval = 2;
    step(r, SIGN_STARTING);
    // Without play keys the server could only give a key that can delete the account. Ask before the player scans anything.
    int status = request("GET", c->origin, "play-keys", NULL, NULL, r->answer);
    r->no_play_keys = status == 404 || status == 405;
    if (r->no_play_keys && !c->keep_device_key)
        return fail(r, "This Infinity server can't give consoles a limited key yet. Nothing was saved.");
    if (!status) return fail(r, server_error("", NULL, 0, why, sizeof why));

    if (c->app_key[0]) snprintf(body, sizeof body, "{\"device\":\"Switch\",\"appKey\":\"%s\"}", c->app_key);
    else snprintf(body, sizeof body, "{\"device\":\"Switch\"}");
    status = request("POST", c->origin, "discord/oauth/begin", NULL, body, r->answer);
    const char *v = nxj_value(r->answer);
    // The server's sentence for a key it doesn't know is about a game.
    if (status == 403 && nxj_str(nxj_get(nxj_get(v, "error"), "code"), state, sizeof state) && !strcmp(state, "APP_UNKNOWN"))
        return fail(r, "Infinity doesn't know this version of the app. Get the newest one from " INF_SITE ".");
    if (status != 200) return fail(r, server_error(r->answer, "error", status, why, sizeof why));
    if (!nxj_str(nxj_get(v, "url"), r->s.url, sizeof r->s.url) || !nxj_str(nxj_get(v, "pollToken"), token, sizeof token) ||
        (!nxj_str(nxj_get(v, "shownCode"), r->s.code, sizeof r->s.code) && !nxj_str(nxj_get(v, "code"), r->s.code, sizeof r->s.code)))
        return fail(r, "The server's answer makes no sense.");
    nxj_int(nxj_get(v, "expiresIn"), &expires);
    nxj_int(nxj_get(v, "interval"), &interval);
    if (expires < 30 || expires > 3600) expires = 600;
    if (interval < 1 || interval > 30) interval = 2;
    snprintf(body, sizeof body, "{\"pollToken\":\"%s\"}", token);

    r->s.seconds = (int)expires;
    step(r, SIGN_WAITING);
    while (r->s.seconds > 0) {
        if (!c->wait((int)interval * 1000, c->user)) return fail(r, "");
        r->s.seconds -= (int)interval;
        PlatHttpResult h;
        {
            char url[400];
            snprintf(url, sizeof url, "%s/identity/v1/discord/oauth/poll", c->origin);
            h = plat_http("POST", url, NULL, body, r->answer, sizeof r->answer, TIMEOUT);
        }
        if (h.status == 404) break;
        if (h.status == 429 && h.retry_after > 0 && h.retry_after < 120) {
            if (!c->wait(h.retry_after * 1000, c->user)) return fail(r, "");
            r->s.seconds -= h.retry_after;
            continue;
        }
        v = nxj_value(r->answer);
        // No answer, or a moment's trouble at the server: the code is still good, so keep asking.
        if (h.status != 200 || !nxj_str(nxj_get(v, "state"), state, sizeof state)) {
            c->changed(&r->s, c->user);
            continue;
        }
        if (!strcmp(state, "done")) return finished(r, v);
        if (!strcmp(state, "failed")) return fail(r, server_error(r->answer, NULL, h.status, why, sizeof why));
        if (!strcmp(state, "choose")) return choose(r, token, v);
        step(r, !strcmp(state, "confirming") ? SIGN_CONFIRMING : SIGN_WAITING);
    }
    return fail(r, "The code ran out. Start again.");
}

int sign_in(const SignCalls *c) {
    Run *r = calloc(1, sizeof *r);
    if (!r) return 0;
    r->c = c;
    const int ok = run(r);
    memset(r, 0, sizeof *r);
    free(r);
    return ok;
}

int account_login(const Account *a, char *out, size_t cap) {
    if (!is_name(a->name) || !is_key(a->key) || !is_uid(a->uid)) return 0;
    const int n = snprintf(out, cap, "v=1\nname=%s\nkey=%s\nuid=%s\n#end\n", a->name, a->key, a->uid);
    return n > 0 && (size_t)n < cap;
}

// The account id that a pass names: nplnid1.<claims>.<signature>. It comes straight from the server, so nobody checks it here.
static int uid_in(const char *pass, char uid[33]) {
    char part[1400];
    uint8_t claims[1025];
    if (strncmp(pass, "nplnid1.", 8)) return 0;
    const size_t n = strcspn(pass + 8, ".");
    if (n >= sizeof part) return 0;
    memcpy(part, pass + 8, n);
    part[n] = 0;
    const int size = upd_b64url_decode(part, claims, sizeof claims - 1);
    if (size <= 0) return 0;
    claims[size] = 0;
    return nxj_str(nxj_get(nxj_value((const char *)claims), "uid"), uid, 33) && is_uid(uid);
}

int account_uid(const char *origin, Account *a) {
    char body[400], quoted[160], token[512] = "", pass[1400], *answer = calloc(1, ANSWER);
    if (is_uid(a->uid)) {
        free(answer);
        return 1;
    }
    if (answer && nxj_escape(a->name, quoted, sizeof quoted)) {
        snprintf(body, sizeof body, "{\"name\":\"%s\",\"pin\":\"%s\"}", quoted, a->key);
        request("POST", origin, "presence", NULL, body, answer);
        if (nxj_str(nxj_get(nxj_value(answer), "token"), token, sizeof token)) {
            // Newer servers say it at once. An older one says it in a pass, here for the server itself, which nobody takes.
            if (!nxj_str(nxj_get(nxj_value(answer), "uid"), a->uid, sizeof a->uid) || !is_uid(a->uid)) {
                a->uid[0] = 0;
                snprintf(body, sizeof body, "{\"aud\":\"%s\"}", origin);
                request("POST", origin, "tokens", token, body, answer);
                if (!nxj_str(nxj_get(nxj_value(answer), "token"), pass, sizeof pass) || !uid_in(pass, a->uid)) a->uid[0] = 0;
                memset(pass, 0, sizeof pass);
            }
            request("DELETE", origin, "presence", token, NULL, answer);
        }
        memset(body, 0, sizeof body);
        memset(token, 0, sizeof token);
        memset(answer, 0, ANSWER);
    }
    free(answer);
    return is_uid(a->uid) && account_save(origin, a);
}

AccountSays account_check(const char *origin, const Account *a, char *why, size_t cap) {
    char body[400], quoted[160], token[512] = "", code[40] = "", *answer = calloc(1, ANSWER);
    AccountSays says = ACCOUNT_SILENT;
    if (cap) why[0] = 0;
    if (answer && nxj_escape(a->name, quoted, sizeof quoted)) {
        snprintf(body, sizeof body, "{\"name\":\"%s\",\"pin\":\"%s\"}", quoted, a->key);
        const int status = request("POST", origin, "presence", NULL, body, answer);
        memset(body, 0, sizeof body);
        if (nxj_str(nxj_get(nxj_value(answer), "token"), token, sizeof token)) {
            says = ACCOUNT_GOOD;
            request("DELETE", origin, "presence", token, NULL, answer);
        } else if (status == 401 || status == 403) {
            says = ACCOUNT_REFUSED;
            nxj_str(nxj_get(nxj_get(nxj_value(answer), "error"), "code"), code, sizeof code);
            if (status == 401) snprintf(why, cap, "This console's sign-in has ended, maybe on Infinity's website. Sign out here, then sign in again.");
            else if (!strcmp(code, "PRIVACY_REQUIRED")) snprintf(why, cap, "Infinity has a new privacy policy. Accept it at " INF_SITE "/me/account, then press X here.");
            else server_error(answer, "error", status, why, cap);
        }
        memset(token, 0, sizeof token);
        memset(answer, 0, ANSWER);
    }
    free(answer);
    return says;
}

AppKey account_app_key(const char *origin, const Account *a, const char *app, int testing, char key[128], char *why, size_t cap) {
    char body[400], quoted[160], token[512] = "", *answer = calloc(1, ANSWER);
    int ok = 0, status = 0, no = 0;
    key[0] = 0;
    if (cap) why[0] = 0;
    if (answer && nxj_escape(a->name, quoted, sizeof quoted)) {
        snprintf(body, sizeof body, "{\"name\":\"%s\",\"pin\":\"%s\"}", quoted, a->key);
        status = request("POST", origin, "presence", NULL, body, answer);
        const int in = nxj_str(nxj_get(nxj_value(answer), "token"), token, sizeof token);
        if (in) {
            snprintf(body, sizeof body, "{\"game\":\"%s\"%s}", app, testing ? ",\"testing\":true" : "");
            status = request("POST", origin, "play-keys", token, body, answer);
            ok = status == 201 && nxj_str(nxj_get(nxj_value(answer), "key"), key, 128) && is_key(key);
        }
        no = !ok && in && status >= 400 && status < 500 && status != 401 && status != 408 && status != 429;
        // A server from before "testing" doesn't take the word.
        if (!ok && in && (status == 404 || status == 405 || status == 422)) snprintf(why, cap, "This Infinity server can't give a patch a sign-in of its own yet.");
        else if (!ok) server_error(answer, "error", status, why, cap);
        if (in) request("DELETE", origin, "presence", token, NULL, answer);
        memset(body, 0, sizeof body);
        memset(token, 0, sizeof token);
        memset(answer, 0, ANSWER);
    }
    if (!ok) memset(key, 0, 128);
    free(answer);
    return ok ? KEY_OK : no ? KEY_REFUSED : KEY_FAILED;
}

int sign_out(const char *origin) {
    Account a;
    int told = 1;
    if (account_load(origin, &a) == 1) {
        char body[400], quoted[160], token[512] = "", path[40], *answer = calloc(1, ANSWER);
        told = 0;
        if (answer && nxj_escape(a.name, quoted, sizeof quoted)) {
            snprintf(body, sizeof body, "{\"name\":\"%s\",\"pin\":\"%s\"}", quoted, a.key);
            const int status = request("POST", origin, "presence", NULL, body, answer);
            if (status == 401) told = 1;   // ended already
            if (nxj_str(nxj_get(nxj_value(answer), "token"), token, sizeof token)) {
                int plays = 0;   // else it is the console's own key, of a test build
                nxj_bool(nxj_get(nxj_value(answer), "onlyPlays"), &plays);
                snprintf(path, sizeof path, "%s/%.8s", plays ? "play-keys" : "devices", a.key + 2);
                const int ended = request("DELETE", origin, path, token, NULL, answer);
                told = ended == 200 || ended == 204;
            }
            memset(body, 0, sizeof body);
            memset(answer, 0, ANSWER);
        }
        free(answer);
    }
    memset(&a, 0, sizeof a);
    account_forget(origin);
    return told;
}
