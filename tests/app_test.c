// SPDX-License-Identifier: AGPL-3.0-or-later
// The app's logic on this PC: installing, undoing after a power cut at every point, reading patches, and the sign-in against a
// made-up server. tools/app_test.py builds it, makes the patches, and runs it in a folder of its own.
#include "account.h"
#include "fsx.h"
#include "install.h"
#include "list.h"
#include "names.h"
#include "patch.h"
#include "plat_http.h"
#include "seal.h"
#include "server.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TITLE "0100ABCD00010000"
#define DIR_ "atmosphere/contents/" TITLE "/"

static int g_failed, g_checks;
#define CHECK(x) (g_checks++, (x) ? 1 : (g_failed++, printf("FAILED line %d: %s\n", __LINE__, #x), 0))

static char g_root[300];

static const char *at(const char *rel) {
    static char out[4][FSX_PATH];
    static int i;
    i = (i + 1) % 4;
    snprintf(out[i], FSX_PATH, "%s/%s", g_root, rel);
    return out[i];
}

static int holds(const char *rel, const char *text) {
    char *t = fsx_read(at(rel), 1 << 20, NULL);
    const int ok = t && !strcmp(t, text);
    free(t);
    return ok;
}

static void put(const char *rel, const char *text) {
    fsx_mkdirs(at(rel));
    fsx_write(at(rel), text, strlen(text));
}

static void fresh(const char *name) {   // tools/app_test.py starts with an empty folder, and names are used once
    static int n;
    static char base[200];
    if (!base[0]) snprintf(base, sizeof base, "%s", getenv("APP_TEST_DIR"));
    snprintf(g_root, sizeof g_root, "%s/%s%d", base, name, n++);
    fsx_mkdirs(at("x"));
    inst_set_root(g_root);
}

static const char *zip(const char *name) {
    static char out[2][300];
    static int i;
    i ^= 1;
    snprintf(out[i], sizeof out[i], "%s/%s", getenv("APP_TEST_FILES"), name);
    return out[i];
}

static InstResult install(const char *name, const char *version, int replace, char *why) {
    Patch p = {TITLE, "ExampleMP", "", {"4.0.1", "4.0.2"}, 2, !strncmp(version, "9.", 2), "key", "", "", ""};   // 9.x asks for the login, 8.x lets the player choose a server
    if (!strncmp(version, "8.", 2)) strcpy(p.servers, "examplemp");
    snprintf(p.version, sizeof p.version, "%s", version);
    snprintf(p.hash, sizeof p.hash, "%s", name);
    return inst_install(&p, "https://a.example/kart.zip", zip(name), replace, why, 200);
}

// ---- installing
static void test_install(void) {
    char why[200];
    InstRecord *r = malloc(sizeof *r);
    int kept;
    fresh("plain");
    CHECK(inst_load(TITLE, r) == 0);
    CHECK(install("one.zip", "1.0.0", 0, why) == INST_OK);
    CHECK(holds(DIR_ "exefs/subsdk4", "module one"));
    CHECK(holds(DIR_ "romfs/infinity/list.txt", "list"));
    CHECK(!fsx_kind(at("README.txt")));
    CHECK(inst_load(TITLE, r) == 1 && !strcmp(r->state, "installed") && !strcmp(r->patch.version, "1.0.0") && r->nfiles == 2);
    CHECK(!strcmp(r->link, "https://a.example/kart.zip") && !strcmp(r->patch.name, "ExampleMP") && !strcmp(r->patch.signer, "key"));
    CHECK(r->patch.nversions == 2 && patch_fits(&r->patch, "4.0.2") && !patch_fits(&r->patch, "4.0") && inst_intact(r));
    CHECK(install("one.zip", "1.0.0", 0, why) == INST_OK);   // again: nothing to do
    // An update drops a file and changes the other.
    CHECK(install("two.zip", "2.0.0", 0, why) == INST_OK);
    CHECK(holds(DIR_ "exefs/subsdk4", "module two") && !fsx_kind(at(DIR_ "romfs/infinity/list.txt")));
    CHECK(inst_load(TITLE, r) == 1 && !strcmp(r->patch.version, "2.0.0") && r->nfiles == 1 && r->nolds == 0);
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && kept == 0);
    CHECK(inst_load(TITLE, r) == 0);
    CHECK(!fsx_kind(at("atmosphere")));   // the folders were ours, so they went too
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK);

    // The same file was there before (copied by hand): taken over without a question.
    fresh("same");
    put(DIR_ "exefs/subsdk4", "module one");
    CHECK(install("one.zip", "1.0.0", 0, why) == INST_OK);
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK);
    CHECK(!fsx_kind(at(DIR_ "exefs/subsdk4")) && fsx_kind(at(DIR_ "exefs")) == 2);

    // Another mod is there.
    fresh("other");
    put(DIR_ "exefs/subsdk4", "another mod");
    put(DIR_ "exefs/main.npdm", "its other file");
    CHECK(install("one.zip", "1.0.0", 0, why) == INST_CONFLICT && !strcmp(why, DIR_ "exefs/subsdk4"));
    CHECK(holds(DIR_ "exefs/subsdk4", "another mod") && inst_load(TITLE, r) == 0 && !fsx_kind(at("config")));
    CHECK(install("one.zip", "1.0.0", 1, why) == INST_OK);
    CHECK(holds(DIR_ "exefs/subsdk4", "module one"));
    CHECK(install("two.zip", "2.0.0", 0, why) == INST_OK);   // the backup outlives an update
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && kept == 0);
    CHECK(holds(DIR_ "exefs/subsdk4", "another mod") && holds(DIR_ "exefs/main.npdm", "its other file"));
    CHECK(!fsx_kind(at("config/infinity/backup/" TITLE)));

    // The player changed our file since: it stays.
    fresh("changed");
    CHECK(install("one.zip", "1.0.0", 0, why) == INST_OK);
    CHECK(inst_load(TITLE, r) == 1 && inst_intact(r));
    put(DIR_ "exefs/subsdk4", "edited");
    CHECK(inst_load(TITLE, r) == 1 && !inst_intact(r));
    CHECK(install("two.zip", "2.0.0", 0, why) == INST_CONFLICT);
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && kept == 1);
    CHECK(holds(DIR_ "exefs/subsdk4", "edited"));

    fresh("changed-with-backup");
    put(DIR_ "exefs/subsdk4", "another mod");
    CHECK(install("one.zip", "1.0.0", 1, why) == INST_OK);
    put(DIR_ "exefs/subsdk4", "edited");
    CHECK(install("two.zip", "2.0.0", 1, why) == INST_STUCK);
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && kept == 1);
    CHECK(holds(DIR_ "exefs/subsdk4", "edited") && fsx_kind(at("config/infinity/backup/" TITLE)) == 2);

    // Packages that must be refused, with nothing written.
    static const char *const bad[] = {"login.zip", "climbs.zip", "elsewhere.zip", "othergame.zip", "cheats.zip", "empty.zip", "cut.zip",
                                      "crc.zip", "twice.zip", "missing.zip", "npdm.zip", "main.zip", "rtld.zip", "sdk.zip", "ten.zip", "capitals.zip",
                                      "under.zip", "nro.zip", "nrr.zip", "nso.zip", "login-dot.zip", "login-space.zip", "folder-dot.zip", "folder-space.zip",
                                      "stream.zip", "accent.zip", "long.zip", "server.zip"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        fresh("bad");
        if (!CHECK(install(bad[i], "1.0.0", 1, why) == INST_BAD_PACKAGE && why[0])) printf("   %s\n", bad[i]);
        CHECK(!fsx_kind(at("atmosphere")) && !fsx_kind(at("config")));
    }

    // A file on the card where the patch needs a folder: nothing is touched, and an update leaves the version before in its place.
    fresh("above");
    put(DIR_ "romfs/infinity", "the player's");
    CHECK(install("one.zip", "1.0.0", 1, why) == INST_BAD_PACKAGE && strstr(why, "romfs/infinity") && !strstr(why, "Remove") && !fsx_kind(at("config")));
    fresh("above-update");
    CHECK(install("file.zip", "1.0.0", 0, why) == INST_OK && holds(DIR_ "romfs/a", "x"));
    CHECK(install("folder.zip", "2.0.0", 0, why) == INST_BAD_PACKAGE && strstr(why, "Remove the patch") && inst_load(TITLE, r) == 1 && !strcmp(r->patch.version, "1.0.0") && inst_intact(r));
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && install("folder.zip", "2.0.0", 0, why) == INST_OK && holds(DIR_ "romfs/a/b", "x"));
    CHECK(install("file.zip", "3.0.0", 1, why) == INST_STUCK && holds(DIR_ "romfs/a/b", "x"));   // and the other way round

    // The player's login goes to the patches that ask for it, and leaves with them.
    static const char login[] = DIR_ "romfs/infinity/login.txt";
    fresh("login");
    CHECK(inst_clean_logins("k") == 1 && !inst_give_login(TITLE, "one") && !fsx_kind(at("atmosphere")));
    CHECK(install("two.zip", "1.0.0", 0, why) == INST_OK && !inst_give_login(TITLE, "one") && !fsx_kind(at(login)));
    CHECK(install("two.zip", "9.0.0", 0, why) == INST_OK && inst_give_login(TITLE, "one") && holds(login, "one"));
    CHECK(inst_load(TITLE, r) == 1 && r->patch.login == 1 && r->nfiles == 1);
    CHECK(inst_give_login(TITLE, "another") && holds(login, "another") && inst_give_login(TITLE, "another") && inst_clean_logins("k") == 1);
    CHECK(install("one.zip", "9.1.0", 0, why) == INST_OK && holds(login, "another") && holds(DIR_ "romfs/infinity/list.txt", "list"));
    // The player's own key, which test builds gave to patches once, is taken away. One that is for the patch's app stays.
    CHECK(inst_give_login(TITLE, "v=1\nname=P\nkey=k2\nuid=u\n#end\n") && inst_clean_logins("k") == 1 && inst_login_is(TITLE, "P", "u"));
    CHECK(inst_give_login(TITLE, "v=1\nname=P\nkey=k\nuid=u\n#end\n") && inst_clean_logins("k") == 1 && !fsx_kind(at(login)) && holds(DIR_ "exefs/subsdk4", "module one"));
    CHECK(inst_give_login(TITLE, "x") && inst_give_login(TITLE, NULL) && !fsx_kind(at(login)) && inst_give_login(TITLE, "x") && inst_clean_logins(NULL) == 1 && !fsx_kind(at(login)));
    // A version that asks for none loses it.
    CHECK(inst_give_login(TITLE, "one") && install("two.zip", "2.0.0", 0, why) == INST_OK && inst_clean_logins("k") == 1 && !fsx_kind(at(login)));
    CHECK(install("two.zip", "9.0.0", 0, why) == INST_OK && inst_give_login(TITLE, "one") && holds(login, "one"));
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && kept == 0 && !fsx_kind(at("atmosphere")));
    // Beside files of the player's own, only ours goes.
    put(DIR_ "romfs/infinity/theirs.txt", "theirs");
    CHECK(install("two.zip", "9.0.0", 0, why) == INST_OK && inst_give_login(TITLE, "one"));
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && !fsx_kind(at(login)) && holds(DIR_ "romfs/infinity/theirs.txt", "theirs"));

    // One from Infinity's list keeps its login as long as somebody is signed in.
    fresh("own-login");
    Patch listed = {TITLE, "ExampleMP", "1.0.0", {"4.0.1"}, 1, 1, "key", "hash", "examplemp", ""};
    CHECK(inst_install(&listed, "https://a.example/kart.zip", zip("two.zip"), 0, why, sizeof why) == INST_OK && inst_load(TITLE, r) == 1 && !strcmp(r->patch.app, "examplemp"));
    CHECK(!inst_login_is(TITLE, "P", "u") && inst_clean_logins("k") == 1 && !fsx_kind(at(login)));
    CHECK(inst_give_login(TITLE, "v=1\nname=P\nkey=k\nuid=u\n#end\n") && inst_login_is(TITLE, "P", "u") && !inst_login_is(TITLE, "P", "v") && !inst_login_is(TITLE, "Q", "u"));
    CHECK(inst_clean_logins("other") == 1 && inst_clean_logins("k") == 1 && inst_login_is(TITLE, "P", "u"));
    CHECK(inst_clean_logins(NULL) == 1 && !fsx_kind(at(login)) && inst_give_login(TITLE, "x"));
    // The next version of the same app keeps it. A patch by link never finds it, whatever app it names, and neither does another app's.
    Patch next = listed;
    strcpy(next.version, "1.1.0");
    CHECK(inst_install(&next, "https://a.example/kart.zip", zip("one.zip"), 0, why, sizeof why) == INST_OK && holds(login, "x"));
    strcpy(next.app, "othermp");
    CHECK(inst_install(&next, "https://a.example/kart.zip", zip("two.zip"), 0, why, sizeof why) == INST_OK && !fsx_kind(at(login)) && inst_give_login(TITLE, "x"));
    next.app[0] = 0, strcpy(next.servers, "othermp");
    CHECK(inst_install(&next, "https://a.example/kart.zip", zip("one.zip"), 0, why, sizeof why) == INST_OK && !fsx_kind(at(login)) && inst_give_login(TITLE, "x"));
    strcpy(next.servers, "examplemp");
    CHECK(inst_install(&next, "https://a.example/kart.zip", zip("two.zip"), 0, why, sizeof why) == INST_OK && !fsx_kind(at(login)) && inst_give_login(TITLE, "x"));
    CHECK(inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && !kept && !fsx_kind(at("atmosphere")) && !inst_give_login(TITLE, "x") && !fsx_kind(at("atmosphere")));
    listed.login = 0;
    CHECK(inst_install(&listed, "https://a.example/kart.zip", zip("two.zip"), 0, why, sizeof why) == INST_OK && !inst_give_login(TITLE, "x") && !fsx_kind(at(login)));

    // The server that the player chose goes to a patch that asks for it, and leaves with it.
    static const char server[] = DIR_ "romfs/infinity/server.txt";
    fresh("server");
    CHECK(!inst_give_server(TITLE, "x") && install("two.zip", "1.0.0", 0, why) == INST_OK && !inst_give_server(TITLE, "x") && !fsx_kind(at(server)));
    CHECK(install("two.zip", "8.0.0", 0, why) == INST_OK && inst_load(TITLE, r) == 1 && !strcmp(r->patch.servers, "examplemp") && inst_give_server(TITLE, "x") && holds(server, "x"));
    CHECK(inst_give_server(TITLE, "y") && holds(server, "y") && install("one.zip", "8.1.0", 0, why) == INST_OK && holds(server, "y"));
    CHECK(install("two.zip", "2.0.0", 0, why) == INST_OK && !inst_give_server(TITLE, "z") && inst_give_server(TITLE, NULL) && !fsx_kind(at(server)));
    CHECK(install("two.zip", "8.0.0", 0, why) == INST_OK && inst_give_server(TITLE, "x") && inst_remove(TITLE, &kept, why, sizeof why) == INST_OK && !kept && !fsx_kind(at("atmosphere")));

    // The link of a removed patch is remembered, and only as a link.
    char link[LINK_SIZE];
    fresh("link");
    CHECK(!inst_old_link(TITLE, link) && !link[0] && inst_keep_link(TITLE, "https://a.example/x.zip"));
    CHECK(inst_old_link(TITLE, link) && !strcmp(link, "https://a.example/x.zip") && !inst_keep_link("../../x", "https://a.example/x.zip"));
    put("config/infinity/removed/" TITLE ".txt", "file:///x");
    CHECK(!inst_old_link(TITLE, link) && !link[0]);

    // A record of the test builds before links: still known, and its files too.
    fresh("before");
    CHECK(install("two.zip", "1.0.0", 0, why) == INST_OK && inst_load(TITLE, r) == 1);
    char old[600];
    snprintf(old, sizeof old, "v=1\nstate=installed\ntitle=" TITLE "\ngame=examplemp\nversion=0.2.0\npackage=x\nlibrary=y\nlogin=1\nfile=%s %s\n", r->files[0].hash, r->files[0].path);
    CHECK(fsx_state_write(at("config/infinity/installed/" TITLE ".txt"), old));
    CHECK(inst_load(TITLE, r) == 1 && !strcmp(r->patch.name, "examplemp") && r->patch.login && !r->link[0] && inst_intact(r) && patch_fits(&r->patch, "4.0.1"));
    CHECK(install("one.zip", "3.0.0", 0, why) == INST_OK && inst_load(TITLE, r) == 1 && r->link[0] && !strcmp(r->patch.name, "ExampleMP"));
    free(r);
}

// ---- power cuts
static jmp_buf g_cut;
static int g_steps, g_cut_at;

static void count(void) {
    if (++g_steps == g_cut_at) longjmp(g_cut, 1);
}

typedef enum { DO_INSTALL, DO_REPLACE, DO_UPDATE, DO_REMOVE } What;

static void prepare(What what) {
    char why[200];
    if (what != DO_INSTALL) put(DIR_ "exefs/subsdk4", "another mod");
    if ((what == DO_UPDATE || what == DO_REMOVE) && !CHECK(install("one.zip", "1.0.0", 1, why) == INST_OK)) printf("   %s\n", why);
}

static void act(What what) {
    char why[200];
    if (what == DO_REMOVE) CHECK(inst_remove(TITLE, NULL, why, sizeof why) == INST_OK);
    else CHECK(install(what == DO_UPDATE ? "two.zip" : "one.zip", "2.0.0", 1, why) == INST_OK);
}

static int cut(void (*f)(What), What what, int where) {   // 1 when the power went before f was done
    g_steps = 0;
    g_cut_at = where;
    fsx_step = count;
    const int out = setjmp(g_cut);
    if (!out) f(what);
    fsx_step = NULL;
    return out;
}

static void recover(What what) {
    (void)what;
    CHECK(inst_recover() >= 0);
}

// Either the patch is there whole, or the card is as it was before the app touched it.
static void check_whole(What what) {
    InstRecord *r = malloc(sizeof *r);
    const int have = inst_load(TITLE, r);
    CHECK(have >= 0);
    if (have) {
        CHECK(!strcmp(r->state, "installed"));
        const int two = !strcmp(r->patch.hash, "two.zip");
        CHECK(holds(DIR_ "exefs/subsdk4", two ? "module two" : "module one"));
        CHECK(two ? !fsx_kind(at(DIR_ "romfs/infinity/list.txt")) : holds(DIR_ "romfs/infinity/list.txt", "list"));
        CHECK(inst_remove(TITLE, NULL, NULL, 0) == INST_OK);
    }
    if (what == DO_INSTALL) CHECK(!fsx_kind(at("atmosphere")));
    else CHECK(holds(DIR_ "exefs/subsdk4", "another mod") && !fsx_kind(at(DIR_ "romfs")));
    CHECK(!fsx_kind(at("config/infinity/backup/" TITLE)) && !fsx_kind(at("config/infinity/tmp/file")));
    free(r);
}

static void test_power_cuts(void) {
    int points = 0;
    for (What what = DO_INSTALL; what <= DO_REMOVE; what++) {
        for (int where = 1;; where++) {
            fresh("cut");
            prepare(what);
            const int before = g_failed, was_cut = cut(act, what, where);
            CHECK(inst_recover() >= 0);
            check_whole(what);
            // The power goes again while the app is cleaning up, at each point of that.
            for (int again = 1; was_cut; again++) {
                fresh("cut");
                prepare(what);
                cut(act, what, where);
                const int second = cut(recover, what, again);
                CHECK(inst_recover() >= 0);
                check_whole(what);
                points++;
                if (!second || g_failed != before) break;
            }
            if (g_failed != before) {
                printf("   doing %d, power cut at change %d\n", what, where);
                return;
            }
            if (!was_cut) break;
        }
    }
    printf("power cuts: %d places tried\n", points);
}

// ---- patches and their links
static int read_(const char *name, Patch *p, char *why) { return patch_read(zip(name), p, why, 200); }

static int link_is(const char *typed, const char *want) {
    char out[LINK_SIZE];
    return link_read(typed, out) && !strcmp(out, want);
}

static void test_patch(void) {
    char why[200], text[200], other[24], long_[500];
    Patch p;
    CHECK(read_("signed.zip", &p, why) && !strcmp(p.name, "Example\xC3\xA9MP") && !strcmp(p.version, "1.2.0") && !strcmp(p.title, TITLE) && p.login);
    CHECK(p.nversions == 2 && patch_fits(&p, "4.0.1") && patch_fits(&p, "4.0.2") && !patch_fits(&p, "4.0.3") && strlen(p.hash) == 64);
    patch_versions(&p, text, sizeof text);
    CHECK(!strcmp(text, "4.0.1, 4.0.2") && strlen(p.signer) == 43 && patch_print(&p, text) && strlen(text) == 19);
    CHECK(!p.servers[0] && read_("servers.zip", &p, why) && !strcmp(p.servers, "examplemp") && p.signer[0]);
    // Made without a key, by hand.
    CHECK(read_("unsigned.zip", &p, why) && !p.signer[0] && !p.login && !patch_print(&p, other) && !other[0]);
    CHECK(read_("otherkey.zip", &p, why) && patch_print(&p, other) && strcmp(text, other));
    // Signed, then touched: a file changed, one added, one taken away, one renamed, the manifest changed, somebody else's name on it.
    static const char *const touched[] = {"s-changed.zip", "s-added.zip", "s-missing.zip", "s-renamed.zip", "s-manifest.zip", "s-key.zip", "s-garbage.zip"};
    for (size_t i = 0; i < sizeof touched / sizeof *touched; i++)
        if (!CHECK(!read_(touched[i], &p, why) && strstr(why, "signature"))) printf("   %s: %s\n", touched[i], why);
    // What is wrong is named, for whoever makes the patch.
    static const char *const wrong[][2] = {
        {"f-none.zip", "it has no patch.json"}, {"f-text.zip", "infinity_patch"}, {"f-format.zip", "newer version of the app"}, {"f-name.zip", "\"name\""},
        {"f-lines.zip", "\"name\""}, {"f-version.zip", "\"version\""}, {"f-plus.zip", "\"version\""}, {"f-game.zip", "\"game_id\""}, {"f-climbs.zip", "\"game_id\""},
        {"f-versions.zip", "\"game_versions\""}, {"f-many.zip", "\"game_versions\""}, {"f-lines2.zip", "\"game_versions\""}, {"f-login.zip", "\"login\""},
        {"f-servers.zip", "\"servers\""}, {"f-servers2.zip", "\"servers\""}, {"f-servers3.zip", "\"servers\""},
        {"page.html", "doesn't lead to a zip"}, {"cut.zip", "doesn't lead to a zip"}, {"missing.zip", "can't be read"},
    };
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++)
        if (!CHECK(!read_(wrong[i][0], &p, why) && strstr(why, wrong[i][1]))) printf("   %s: %s\n", wrong[i][0], why);

    CHECK(link_is("https://a.example/x.zip", "https://a.example/x.zip") && link_is("  a.example/x.zip ", "https://a.example/x.zip"));
    CHECK(link_is("https://a.example/x.zip?ref=main&y=1#z", "https://a.example/x.zip?ref=main&y=1#z"));
    static const char *const bad[] = {"", "   ", "https://", "https:///x", "ftp://a.example/x", "file:///x", "https://good.example@bad.example/x", "https://a.example/a b",
                                      "http://a.example/x", "https://a.example/\nx", "https://a.example/<x>", "?x", "/x"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        if (!CHECK(!link_read(bad[i], long_) && !long_[0])) printf("   %s\n", bad[i]);
    char big[LINK_SIZE + 100];
    memset(big, 'a', sizeof big);
    big[sizeof big - 1] = 0;
    CHECK(!link_read(big, long_));
#ifdef INF_TEST_BUILD
    CHECK(link_is("http://192.168.1.2:8000/x", "http://192.168.1.2:8000/x") && !link_read("http://8.8.8.8/x", long_) && !link_read("http://192.168.1.2.example/x", long_));
#else
    CHECK(!link_read("http://192.168.1.2:8000/x", long_));
#endif
    link_host("https://a.example:8443/x/y.zip?z", text, sizeof text);
    CHECK(!strcmp(text, "a.example:8443"));
    link_host("", text, sizeof text);
    CHECK(!text[0]);
}

// ---- the rules for a zip (tools/rule_cases.py): what is taken goes in whole and out again, with the app's own files beside it
static void test_rules(void) {
    char *rules = fsx_read(zip("rules.txt"), 1 << 16, NULL), file[100], why[200];
    int want, n = 0;
    CHECK(rules != NULL);
    for (char *line = rules; line && sscanf(line, "%99s %d", file, &want) == 2; line = strchr(line, '\n') + 1, n++) {
        char path[120];
        Patch p;
        snprintf(path, sizeof path, "rules/%s", file);
        fresh("rule");
        int ok = read_(path, &p, why);
        if (ok) {
            const InstResult r = inst_install(&p, "https://a.example/x.zip", zip(path), 0, why, sizeof why);
            ok = r == INST_OK;
            if (!CHECK(ok || r == INST_BAD_PACKAGE)) printf("   %s: refused late: %s\n", file, why);
        }
        if (!CHECK(ok == want)) printf("   %s: %s: %s\n", file, ok ? "taken" : "refused", why);
        if (ok) {
            int kept = 0;
            if (!CHECK((!p.login || inst_give_login(p.title, "x")) && (!p.servers[0] || inst_give_server(p.title, "x")))) printf("   %s: no login or server\n", file);
            if (!CHECK(inst_remove(p.title, &kept, why, sizeof why) == INST_OK && !kept)) printf("   %s: it stays: %s\n", file, why);
        }
        if (!CHECK(!fsx_kind(at("atmosphere")))) printf("   %s: something is left\n", file);
    }
    CHECK(n > 60);
    free(rules);
}

// ---- Infinity's list. The texts are made by tools/app_test.py
static int read_list(const char *name, ListItem **out) {
    char *text = fsx_read(zip(name), LIST_BYTES, NULL);
    const int n = text ? list_read(text, NULL, out) : -100;
    free(text);
    return n;
}

static int reach(const char *app, const char *title, const char *version) {
    Patch p;
    memset(&p, 0, sizeof p);
    strcpy(p.app, app), strcpy(p.title, title), strcpy(p.version, version);
    return list_reach(&p);
}

static int is_title(const char *title) { return !strcmp(title, TITLE); }

int seal_needed;   // INF_SEAL_NEEDED here

static void test_list(void) {
    char why[200];
    ListItem *list = NULL;
    Patch p;
    int n = read_list("list.json", &list);
    // While no seal is needed, one entry more is there: the good one that has none.
    CHECK(n == 8 && list_find(list, n, "noseal", TITLE) >= 0 && list_find(list, n, "examplemp", TITLE) == 0);
    free(list);
    CHECK(read_list("sample-refuse.json", &list) == 1);   // "an empty seal"
    free(list);
    seal_needed = 1;
    n = read_list("list.json", &list);
    // Of the wrong entries none is there, and the right ones beside them are.
    if (!CHECK(n == 7)) {
        printf("   %d entries\n", n);
        for (int i = 0; i < n; i++) printf("   %s %s %d\n", list[i].patch.app, list[i].patch.name, list[i].gone);
        return;
    }
    const int one = list_find(list, n, "examplemp", TITLE);
    CHECK(one == 0 && list_find(list, n, "examplemp", "0100ABCD00020000") == 1 && list_find(list, n, "other", TITLE) < 0 && list_find(list, n, "backmp", TITLE) < 0);
    const ListItem *t = &list[one];
    CHECK(!strcmp(t->patch.name, "Example\xC3\xA9MP") && !strcmp(t->developer, "Some Body") && !strcmp(t->about, "One line. And another") && t->verified && t->patch.login);
    CHECK(!strcmp(t->link, "https://files.example/examplemp-1.2.0.zip") && strlen(t->picture) == 64 && t->size > 0 && t->patch.nversions == 2 && !t->gone);
    CHECK(!list[1].verified && !list[1].picture[0] && !list[1].patch.login);
    // The zip is what the list says, and only that one.
    CHECK(patch_read(zip("signed.zip"), &p, why, sizeof why) && !list_differs(t, &p) && list_gone(list, n, &p) < 0);
    CHECK(patch_read(zip("otherkey.zip"), &p, why, sizeof why) && list_differs(t, &p) && !strcmp(list_differs(t, &p), "content"));
    static const struct { int field; const char *what; } fields[] = {{0, "game"}, {1, "version"}, {2, "signature"}, {3, "sign-in"}, {4, "game versions"}, {5, "game versions"}, {6, "signature"}, {7, "servers"}};
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
        CHECK(patch_read(zip("signed.zip"), &p, why, sizeof why));
        if (fields[i].field == 0) p.title[0] = '1';
        if (fields[i].field == 1) strcpy(p.version, "1.2.1");
        if (fields[i].field == 2) p.signer[0] ^= 1;
        if (fields[i].field == 3) p.login = 0;
        if (fields[i].field == 4) p.nversions = 1;
        if (fields[i].field == 5) strcpy(p.versions[1], "4.0.9");
        if (fields[i].field == 6) p.signer[0] = 0;
        if (fields[i].field == 7) strcpy(p.servers, "examplemp");
        const char *what = list_differs(t, &p);
        if (!CHECK(what && !strcmp(what, fields[i].what))) printf("   %s: %s\n", fields[i].what, what ? what : "nothing");
    }
    // Taken back: these files for good, or a whole app for now. What came by a link belongs to no app.
    memset(&p, 0, sizeof p);
    memset(p.hash, 'b', 64);
    CHECK((n = list_gone(list, 7, &p)) >= 0 && list[n].gone == 1 && !strcmp(list[n].about, "It breaks saved games."));
    memset(p.hash, 'c', 64);
    CHECK(list_gone(list, 7, &p) >= 0);
    strcpy(p.app, "backmp");
    CHECK((n = list_gone(list, 7, &p)) >= 0 && list[n].gone == 1);
    strcpy(p.app, "examplemp");   // another app has the same file, and still offers it
    CHECK(list_gone(list, 7, &p) < 0);
    p.app[0] = 0;
    memset(p.hash, 'd', 64);
    CHECK(list_gone(list, 7, &p) < 0);
    strcpy(p.app, "pausedmp");
    CHECK((n = list_gone(list, 7, &p)) >= 0 && list[n].gone == 2 && !strcmp(list[n].patch.name, "PausedMP"));
    strcpy(p.app, "gonemp");
    CHECK((n = list_gone(list, 7, &p)) >= 0 && list[n].gone == 2);
    strcpy(p.app, "examplemp");
    CHECK(list_gone(list, 7, &p) < 0);
    free(list);
    // What Infinity's own server writes: a list, the zip of its good entry, and that one's picture.
    char hash[65];
    size_t size = 0;
    if (CHECK((n = read_list("sample-list.json", &list)) == 5) && CHECK((n = list_find(list, 5, "starblazer", "0123456789ABCDEF")) >= 0)) {
        t = &list[n];
        CHECK(patch_read(zip("sample-patch.zip"), &p, why, sizeof why) && !list_differs(t, &p) && patch_fits(&p, "4.0.1") && list_gone(list, 5, &p) < 0);
        CHECK(fsx_hash(zip("sample-picture.png"), hash) && !strcmp(hash, t->picture));
        char *picture = fsx_read(zip("sample-picture.png"), LIST_PICTURE, &size);
        CHECK(picture && list_picture_ok(picture, size));
        free(picture);
        strcpy(p.hash, "4d92e6af42f62302ae3919f8f615b70c52c492a5cc6a31bd303097b8bcdcfefc");
        CHECK((n = list_gone(list, 5, &p)) >= 0 && list[n].gone == 1);
        p.hash[0] = 0;
        strcpy(p.app, "moonwalker");
        CHECK((n = list_gone(list, 5, &p)) >= 0 && !strcmp(list[n].about, "Online play for Moonwalker is paused for now."));
        strcpy(p.app, "spaceracer");
        CHECK((n = list_gone(list, 5, &p)) >= 0 && list[n].gone == 2);
    }
    free(list);
    // Answers that aren't a list, and lists for a newer app.
    static const char *const no[] = {"", "<html>sign in to this wifi</html>", "{}", "[]", "{\"format\":1,\"platform\":\"switch\"}", "{\"format\":1,\"platform\":\"other\",\"patches\":[]}",
                                     "{\"format\":1,\"platform\":\"switch\",\"patches\":[{\"state\":\"ok\"", "{\"format\":\"1\",\"platform\":\"switch\",\"patches\":[]}"};
    for (size_t i = 0; i < sizeof no / sizeof *no; i++)
        if (!CHECK(list_read(no[i], NULL, &list) == LIST_NOT && !list)) printf("   %s\n", no[i]);
    CHECK(list_read("{\"format\":2,\"platform\":\"switch\",\"patches\":[]}", NULL, &list) == LIST_NEWER && !list);
    CHECK(list_read("{\"format\":1,\"platform\":\"switch\",\"patches\":[]}", NULL, &list) == 0 && list);
    free(list);
    char *text = fsx_read(zip("long.json"), LIST_BYTES, NULL);   // only what is for a game on this console is looked at
    CHECK(text && (n = list_read(text, is_title, &list)) == 300 && list_find(list, n, "app2999", TITLE) == 299);
    free(list), free(text);
    // The seals of Identity's samples. The app that players get takes none of them.
    static const char sample[] = "GmhmV0r-wUMpgPPQ3zkDApPtXTb7MgLEjJDK4c95FJkgZSlCEDuCfqzUliwXoczI-iUllSsa_WlUwpCtREFiCA", *const file = "d94eb9f79a2767e1c3807bd53373f9f7defbd7dcd84fff87fa4877c0700c72fa";
    CHECK(read_list("sample-refuse.json", &list) == 0);
    free(list);
    CHECK(seal_by(SAMPLE_KEY, "starblazer", "0.8.0", file, 612, "0123456789ABCDEF", sample) && seal_ok("starblazer", "0.8.0", file, 612, "0123456789ABCDEF", sample));
    CHECK(!seal_by(RELEASE_KEY, "starblazer", "0.8.0", file, 612, "0123456789ABCDEF", sample) && !seal_by("", "starblazer", "0.8.0", file, 612, "0123456789ABCDEF", sample));
    CHECK(!seal_ok("starblazer", "0.8.0", file, 612, "0123456789abcdef", sample) && !seal_ok("starblazer", "0.8.0", file, -612, "0123456789ABCDEF", sample));

    // Which developer's patches of which app the player took at their own risk.
    fresh("agreed");
    CHECK(!list_agreed("examplemp", "Some Body") && list_agree("examplemp", "Some Body") && list_agreed("examplemp", "Some Body"));
    CHECK(!list_agreed("examplemp", "Some") && !list_agreed("examplemp", "") && !list_agreed("examplemp2", "Some Body") && !list_agreed("v=1", ""));
    CHECK(list_agree("examplemp2", "") && list_agree("examplemp", "Some Body") && list_agree("other", "Somebody Else"));
    CHECK(list_agreed("examplemp2", "") && list_agreed("examplemp", "Some Body") && list_agreed("other", "Somebody Else"));
    char *said = fsx_read(at("config/infinity/community.txt"), 4096, NULL);
    CHECK(said && !strncmp(said, "v=1\nexamplemp Some Body\nexamplemp2 \nother Somebody Else\n", 56));
    free(said);

    // The highest version that was here. Nothing below it is taken any more, except what takes back.
    fresh("versions");
    CHECK((n = read_list("list.json", &list)) == 7 && list_drop_older(list, n) == 7);
    CHECK(reach("examplemp", TITLE, "1.1.0") && reach("examplemp2", TITLE, "9.0.0") && list_drop_older(list, n) == 7);
    CHECK(reach("examplemp", TITLE, "1.2.0") && reach("examplemp", TITLE, "0.9.0") && reach("examplemp", TITLE, "1.2.0-rc.1") && reach("examplemp", TITLE, "x") && reach("", TITLE, "2.0.0"));
    CHECK(holds("config/infinity/versions.txt", "v=1\nexamplemp2 " TITLE "=9.0.0\nexamplemp " TITLE "=1.2.0\n#end\n"));
    CHECK(list_drop_older(list, n) == 7);
    // Its patch for another game has versions of its own, and what takes back stays.
    CHECK(reach("backmp", TITLE, "5.0.0") && reach("examplemp", TITLE, "1.10.0") && (n = list_drop_older(list, n)) == 6);
    CHECK(list_find(list, n, "examplemp", TITLE) < 0 && list_find(list, n, "examplemp", "0100ABCD00020000") == 0 && list_find(list, n, "third-mp1", TITLE) == 5 && list[1].gone);
    CHECK(reach("examplemp", "0100ABCD00020000", "1.2.1") && list_drop_older(list, n) == 5);
    free(list);
    // Only a picture as the server makes them is ever given to the library that draws it.
    static const struct { const char *name; int ok; } pictures[] = {{"p-good.png", 1}, {"p-large.png", 0}, {"p-wide.png", 0}, {"p-deep.png", 0}, {"p-jpeg.png", 0}, {"p-short.png", 0}};
    for (size_t i = 0; i < sizeof pictures / sizeof *pictures; i++) {
        size_t size = 0;
        char *data = fsx_read(zip(pictures[i].name), 1 << 22, &size);
        if (!CHECK(data && list_picture_ok(data, size) == pictures[i].ok)) printf("   %s\n", pictures[i].name);
        free(data);
    }
}

// ---- apps that have another short name now
static int renamed(const char *aliases) {
    char text[600];
    snprintf(text, sizeof text, "{\"issuer\":\"https://id.example\",\"keys\":[{\"kid\":\"id1\",\"x\":\"}\"}],\"gameAliases\":%s}", aliases);
    return names_read(text);
}

static void test_names(void) {
    static const char *const good[] = {"a", "examplemp2", "example-mp", "1-2-3", "aaaaaaaaaaaaaaaaaaaaaaaa"}, *const bad[] = {"", "-", "-a", "a-", "a--b", "Example", "a/b", "a.b", "a b", "a_b", "aaaaaaaaaaaaaaaaaaaaaaaaa"};
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) CHECK(names_id_ok(good[i]));
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
        if (!CHECK(!names_id_ok(bad[i]))) printf("   %s\n", bad[i]);
    fresh("names");
    names_load();
    CHECK(!strcmp(names_now("old"), "old") && names_same("old", "old") && !names_same("old", "new-name") && names_keep() && !fsx_kind(at("config/infinity/renamed.txt")));   // nothing to say, no file
    CHECK(renamed("{ \"old\" : \"new-name\" , \"older\":\"new-name\",\"o\\u0074her\":\"another\"}") == 3);
    CHECK(!strcmp(names_now("old"), "new-name") && names_same("old", "older") && names_same("new-name", "older") && !names_same("old", "other") && !strcmp(names_now("other"), "another") && !strcmp(names_now(""), ""));
    CHECK(names_keep() && holds("config/infinity/renamed.txt", "v=1\nold=new-name\nolder=new-name\nother=another\n#end\n"));
    // What isn't the server's answer leaves them as they are.
    static const char *const no[] = {"", "<html>", "[]", "{}", "{\"keys\":7}", "{\"keys\":[],\"gameAliases\":[]}", "{\"keys\":[],\"gameAliases\":{\"a\":\"b\"", "{\"keys\":[],\"gameAliases\":{\"a\" \"b\"}}", "{\"error\":{\"code\":\"RATE_LIMITED\"}}"};
    for (size_t i = 0; i < sizeof no / sizeof *no; i++)
        if (!CHECK(names_read(no[i]) == -1 && names_same("old", "older"))) printf("   %s\n", no[i]);
    // Names that can't be any, and one that is there twice.
    CHECK(renamed("{\"a\":7,\"b\":\"../x\",\"B\":\"b\",\"c\":null,\"d\":{\"e\":\"f\"},\"g\":\"h\",\"g\":\"i\",\"same\":\"same\"}") == 1 && !strcmp(names_now("g"), "h") && !strcmp(names_now("e"), "e") && !strcmp(names_now("b"), "b"));
    CHECK(!renamed("{}") && !names_same("old", "older"));
    names_load();
    CHECK(names_same("old", "older") && !strcmp(names_now("other"), "another"));   // from the card
    CHECK(!names_read("{\"keys\":[]}") && names_keep() && holds("config/infinity/renamed.txt", "v=1\n#end\n"));
    char many[8000] = "{\"keys\":[],\"gameAliases\":{";
    for (int i = 0; i < 300; i++) sprintf(many + strlen(many), "%s\"old%d\":\"new%d\"", i ? "," : "", i, i);
    strcat(many, "}}");
    const int most = names_read(many);
    CHECK(most == 100 && names_same("old99", "new99") && !names_same("old100", "new100") && names_keep());
    names_load();
    CHECK(names_same("old99", "new99") && names_same("old0", "new0"));

    // What was agreed to, installed and chosen under the old name counts under the new one.
    CHECK(renamed("{}") == 0);
    CHECK(list_agree("old", "Some Body") && list_agree("other", "Some Body") && reach("old", TITLE, "1.4.0") && reach("other", TITLE, "9.0.0"));
    ServerChoice c;
    srv_choice("old", &c);
    c.chosen = 1, strcpy(c.address, "https://a.example"), strcpy(c.name, "A");
    CHECK(srv_remember(&c) && !list_agreed("new-name", "Some Body"));
    srv_choice("new-name", &c);
    CHECK(!c.address[0]);
    CHECK(reach("new-name", TITLE, "1.2.0"));   // under both, before anybody said that they are one
    CHECK(renamed("{\"old\":\"new-name\"}") == 1 && list_agreed("new-name", "Some Body") && list_agreed("old", "Some Body") && !list_agreed("new-name", "Some") && !list_agreed("another", "Some Body"));
    srv_choice("new-name", &c);
    CHECK(c.chosen && !strcmp(c.address, "https://a.example") && !strcmp(c.id, "new-name"));
    strcpy(c.address, "https://b.example");
    CHECK(srv_remember(&c) && holds("config/infinity/servers.txt", "v=1\nnew-name.chosen=1\nnew-name.address=https://b.example\nnew-name.name=A\n#end\n"));
    srv_choice("old", &c);
    CHECK(!strcmp(c.address, "https://b.example"));
    ListItem item[2];
    memset(item, 0, sizeof item);
    strcpy(item[0].patch.app, "new-name"), strcpy(item[0].patch.title, TITLE), strcpy(item[0].patch.version, "1.3.0");
    CHECK(list_find(item, 1, "old", TITLE) == 0 && list_find(item, 1, "other", TITLE) < 0 && list_drop_older(item, 1) == 0);   // 1.4.0 was here
    strcpy(item[0].patch.version, "1.4.0");
    CHECK(list_drop_older(item, 1) == 1 && reach("new-name", TITLE, "1.4.0") && reach("new-name", TITLE, "1.5.0") && list_drop_older(item, 1) == 0);
    CHECK(holds("config/infinity/versions.txt", "v=1\nother " TITLE "=9.0.0\nnew-name " TITLE "=1.5.0\n#end\n"));
    Patch p;
    memset(&p, 0, sizeof p);
    strcpy(p.app, "old");
    item[0].gone = 2;
    CHECK(list_gone(item, 1, &p) == 0);
    strcpy(p.app, "other");
    CHECK(list_gone(item, 1, &p) < 0);

    // The list has the app under both names: the new one counts, wherever it stands. What the old one withdrew for good stays so.
    static const char *const orders[] = {"both-old-first.json", "both-new-first.json"};
    for (int i = 0; i < 2; i++) {
        ListItem *list = NULL;
        renamed("{}");
        CHECK(read_list(orders[i], &list) == 4);   // nobody said that they are one app
        free(list);
        renamed("{\"examplemp\":\"example-mp\"}");
        const int n = read_list(orders[i], &list), new_one = list_find(list, n, "examplemp", TITLE);
        CHECK(n == 2 && new_one >= 0 && !strcmp(list[new_one].patch.app, "example-mp") && !strcmp(list[new_one].patch.version, "1.3.0"));
        memset(&p, 0, sizeof p);
        strcpy(p.app, "examplemp");
        CHECK(list_gone(list, n, &p) < 0);
        memset(p.hash, 'b', 64);
        CHECK(list_gone(list, n, &p) >= 0);
        // A patch whose file still names the old one.
        p = list[new_one].patch;
        strcpy(p.servers, "examplemp");
        CHECK(!strcmp(list[new_one].patch.servers, "example-mp") && !list_differs(&list[new_one], &p));
        strcpy(p.servers, "othermp");
        CHECK(list_differs(&list[new_one], &p));
        free(list);
    }
    renamed("{}");

    // Whose repository a release is in.
    char owner[64];
    CHECK(link_owner("https://github.com/anarqz/Some.Mod/releases/download/v0.5.0/nx-patch.zip", owner, sizeof owner) && !strcmp(owner, "anarqz"));
    CHECK(link_owner("https://GitHub.com/anarqz/mod/releases/download/mod/v1.0+2/a..b.zip", owner, sizeof owner) && !strcmp(owner, "anarqz"));
    CHECK(link_owner("https://codeberg.org/some-body/mod/releases/download/1/a.zip", owner, sizeof owner) && !strcmp(owner, "some-body"));
    static const char *const nobody[] = {"", "https://github.com/", "https://github.com/anarqz", "https://github.com/anarqz/mod", "https://github.com/anarqz/mod/archive/a.zip", "https://github.com//mod/releases/download/v1/a.zip",
                                         "https://github.com.example/anarqz/mod/releases/download/v1/a.zip", "https://files.example/anarqz/mod/releases/download/v1/a.zip", "http://github.com/anarqz/mod/releases/download/v1/a.zip",
                                         "https://github.com/an%61rqz/mod/releases/download/v1/a.zip", "https://github.com/anarqz//releases/download/v1/a.zip",
                                         "https://github.com/anarqz/mod/releases/download/../../../../evil/mod/releases/download/v1/a.zip", "https://github.com/anarqz/mod/releases/download/%2e%2e/%2E%2E/a.zip",
                                         "https://github.com/anarqz/../releases/download/v1/a.zip", "https://github.com/../anarqz/releases/download/v1/a.zip", "https://github.com/anarqz/mod?x/releases/download/v1/a.zip",
                                         "https://github.com/anarqz/mod/releases/download/v1/a.zip#x", "https://github.com/anarqz/mod/releases/download/./v1/a.zip"};
    for (size_t i = 0; i < sizeof nobody / sizeof *nobody; i++)
        if (!CHECK(!link_owner(nobody[i], owner, sizeof owner) && !owner[0])) printf("   %s\n", nobody[i]);
    CHECK(!link_owner("https://github.com/anarqz/mod/releases/download/v1/a.zip", owner, 6) && !owner[0]);
}

// ---- the servers of a game
static void test_server(void) {
    static const char text[] =
        "{\"game\":\"examplemp\",\"kind\":\"server\",\"items\":["
        "{\"endpoint\":\"https://far.example\",\"name\":\"Far\\naway\",\"region\":\"eu-west\",\"players\":3,\"capacity\":50,\"identity\":\"https://id.anarqz.dev\",\"official\":true,\"new\":[1]},"
        "{\"endpoint\":\"https://near.example:8460\",\"name\":\"\",\"identity\":\"https://id.infinitymp.dev\"},"
        "{\"endpoint\":\"https://FAR.example\",\"name\":\"Twice\"},"
        "{\"endpoint\":\"https://own.example\",\"name\":\"Own accounts\",\"players\":-4,\"capacity\":999999999},"
        "{\"endpoint\":\"https://other.example\",\"name\":\"Other accounts\",\"identity\":\"https://id.other.example\"},"
        "{\"endpoint\":\"http://93.184.216.34:7000\",\"name\":\"Number\",\"identity\":\"https://id.infinitymp.dev\"},"
        "{\"endpoint\":\"https://a.example/x\"},{\"endpoint\":\"https://a@b.example\"},{\"endpoint\":\"ftp://a.example\"},{\"endpoint\":\"https://a.example:0\"},{\"endpoint\":\"https://a.example:70000\"},"
        "{\"endpoint\":\"https://a.example:8x\"},{\"endpoint\":\"https://\"},{\"endpoint\":\"https://a.example\\nname=x\"},{\"endpoint\":7},{\"name\":\"no address\"},7,null,"
        "{\"endpoint\":\"https://bad-identity.example\",\"identity\":\"https://id.example/path\"}]}";
    static const char infinity[] = "https://id.infinitymp.dev";
    Server *list = NULL;
    int n = srv_read(text, &list), port = 0;
    char host[SRV_ADDRESS], file[600];
    if (!CHECK(n == 5)) return;
    CHECK(!strcmp(list[0].name, "Far away") && !strcmp(list[0].region, "eu-west") && list[0].players == 3 && list[0].capacity == 50 && list[0].official && list[0].ms == SRV_UNKNOWN);
    CHECK(!strcmp(list[1].name, "near.example") && !list[1].official && list[2].players == 0 && list[2].capacity == 100000);
    srv_place(list[1].address, host, sizeof host, &port);
    CHECK(!strcmp(host, "near.example") && port == 8460);
    srv_place("http://93.184.216.34", host, sizeof host, &port);
    CHECK(!strcmp(host, "93.184.216.34") && port == 80);
    srv_place("https://a.example", NULL, 0, &port);
    CHECK(port == 443);
    srv_place("", host, sizeof host, &port);
    CHECK(!host[0]);
    // Infinity's accounts have two names. A patch that needs no account plays anywhere.
    CHECK(srv_usable(&list[0], infinity) && srv_usable(&list[1], infinity) && !srv_usable(&list[2], infinity) && !srv_usable(&list[3], infinity) && srv_usable(&list[2], NULL) && srv_usable(&list[3], NULL));
    // Nobody was asked yet: none is taken. Then those that answer come first, and of those the official ones, however far.
    srv_sort(list, n, infinity);
    CHECK(srv_automatic(list, n, infinity) < 0 && !srv_usable(&list[4], infinity) && !srv_usable(&list[3], infinity));
    list[srv_find(list, n, "https://far.example")].ms = 180;
    list[srv_find(list, n, "https://near.example:8460")].ms = 24;
    list[srv_find(list, n, "https://own.example")].ms = 5;
    list[srv_find(list, n, "https://other.example")].ms = SRV_SILENT;
    list[srv_find(list, n, "http://93.184.216.34:7000")].ms = SRV_SILENT;
    srv_sort(list, n, infinity);
    CHECK(srv_automatic(list, n, infinity) == 0 && !strcmp(list[0].name, "Far away") && !strcmp(list[1].name, "near.example") && !strcmp(list[2].name, "Number") && !strcmp(list[3].name, "Own accounts"));
    // The closest of two official ones, and one of the others when no official one answers.
    list[2].official = 1, list[2].ms = 30;
    srv_sort(list, n, infinity);
    CHECK(srv_automatic(list, n, infinity) == 0 && !strcmp(list[0].name, "Number") && !strcmp(list[1].name, "Far away") && !strcmp(list[2].name, "near.example"));
    list[0].ms = list[1].ms = SRV_SILENT;
    srv_sort(list, n, infinity);
    CHECK(srv_automatic(list, n, infinity) == 0 && !strcmp(list[0].name, "near.example") && list[1].official && list[2].official);
    // An official one whose accounts aren't the player's is of no use.
    list[srv_find(list, n, "https://own.example")].official = 1;
    srv_sort(list, n, infinity);
    CHECK(!strcmp(list[0].name, "near.example"));
    for (int i = 0; i < n; i++) list[i].official = 0;
    list[srv_find(list, n, "https://far.example")].ms = 180;
    srv_sort(list, n, NULL);
    CHECK(srv_automatic(list, n, NULL) == 0 && !strcmp(list[0].name, "Own accounts") && !strcmp(list[1].name, "near.example") && list[4].ms == SRV_SILENT);
    // The one in use comes first to be measured. One that isn't listed is added, and is never taken by itself, however close.
    ServerChoice in_use = {.id = "examplemp"};
    CHECK(srv_keep(&list, n, &in_use, infinity) == n);
    strcpy(in_use.address, "https://far.example");
    CHECK(srv_keep(&list, n, &in_use, infinity) == n && !strcmp(list[0].name, "Far away") && !list[0].unlisted && srv_find(list, n, "https://own.example") > 0);
    strcpy(in_use.address, "https://left.example"), strcpy(in_use.name, "Left");
    n = srv_keep(&list, n, &in_use, infinity);
    if (!CHECK(n == 6 && !strcmp(list[0].name, "Left") && list[0].unlisted && list[0].ms == SRV_UNKNOWN && srv_usable(&list[0], infinity))) return;
    list[0].ms = 1;
    srv_sort(list, n, infinity);
    CHECK(srv_automatic(list, n, infinity) == 0 && !strcmp(list[0].name, "near.example") && !strcmp(list[3].name, "Left") && !srv_usable(&list[4], infinity));
    Server *alone = NULL;
    CHECK(srv_keep(&alone, SRV_NOT, &in_use, NULL) == 1 && alone[0].unlisted && !alone[0].identity[0] && srv_automatic(alone, 1, NULL) < 0);
    free(alone);
    for (int i = 0; i < n; i++) list[i].ms = SRV_SILENT;
    srv_sort(list, n, NULL);
    CHECK(srv_automatic(list, n, NULL) < 0 && srv_automatic(list, 0, NULL) < 0 && srv_find(list, n, "https://nobody.example") < 0);
    free(list);
    static const char *const no[] = {"", "{}", "[]", "<html>", "{\"kind\":\"room\",\"items\":[]}", "{\"kind\":\"server\"}", "{\"items\":[]}", "{\"kind\":\"server\",\"items\":[{\"endpoint\":"};
    for (size_t i = 0; i < sizeof no / sizeof *no; i++)
        if (!CHECK(srv_read(no[i], &list) == SRV_NOT && !list)) printf("   %s\n", no[i]);
    CHECK(srv_read("{\"kind\":\"server\",\"items\":[]}", &list) == 0 && list);
    free(list);
    // All servers of an app's makers sign with its one secret, so they have one public key between them. Each is a server of its own.
    CHECK(srv_read("{\"kind\":\"server\",\"items\":[{\"endpoint\":\"https://eu.example\",\"publicKey\":\"K\",\"official\":true},"
                   "{\"endpoint\":\"https://us.example\",\"publicKey\":\"K\",\"official\":true}]}", &list) == 2);
    CHECK(list && list[0].official && list[1].official && srv_find(list, 2, "https://us.example") == 1);
    free(list);

    // What the card remembers, for each game by itself.
    ServerChoice a, b;
    fresh("choice");
    srv_choice("kart", &a);
    CHECK(!strcmp(a.id, "kart") && !a.chosen && !a.address[0] && !srv_text(&a, file, sizeof file));
    a.chosen = 1, strcpy(a.address, "https://a.example:8460"), strcpy(a.name, "A = B");
    CHECK(srv_remember(&a) && srv_remember(&a) && srv_text(&a, file, sizeof file) && !strcmp(file, "v=1\naddress=https://a.example:8460\nname=A = B\n#end\n") && !srv_text(&a, file, 30));
    srv_choice("kart2", &b);
    CHECK(!b.address[0]);
    strcpy(b.address, "https://b.example"), strcpy(b.name, "B");
    CHECK(srv_remember(&b));
    srv_choice("kart", &a);
    CHECK(a.chosen && !strcmp(a.address, "https://a.example:8460") && !strcmp(a.name, "A = B"));
    a.chosen = 0;
    CHECK(srv_remember(&a));
    srv_choice("kart", &a), srv_choice("kart2", &b);
    CHECK(!a.chosen && a.address[0] && !b.chosen && !strcmp(b.address, "https://b.example"));
    CHECK(holds("config/infinity/servers.txt", "v=1\nkart2.chosen=0\nkart2.address=https://b.example\nkart2.name=B\nkart.chosen=0\nkart.address=https://a.example:8460\nkart.name=A = B\n") ||
          fsx_kind(at("config/infinity/servers.txt")) == 1);   // fsx_state_write adds a line of its own
    put("config/infinity/servers.txt", "v=1\nkart.chosen=1\nkart.address=https://a.example/x\nkart.name=x\n");
    srv_choice("kart", &a);
    CHECK(!a.chosen && !a.address[0] && !a.name[0]);
}

// ---- the sign-in, against a made-up server
#define KEY_DEVICE "d.0123abcd.00112233445566778899aabbccddeeff"
#define KEY_PLAY "d.89abcdef.ffeeddccbbaa99887766554433221100"
#define UID "0123456789abcdef0123456789abcdef"

static struct {
    int says_uid, app_status, in_status;
    const char *in_says;    // what a sign-in is refused with
    int begin_status, polls, deny_name, trade_fails, offline;
    const char *final;      // the poll's last answer
    char log[4000];         // "<method> <path> [body]"
    SignStep steps[40];
    int nsteps, asked, stop_after, waits;
    SignState last;
} S;

static PlatHttpResult answer(char *out, size_t cap, int status, const char *body) {
    snprintf(out, cap, "%s", body);
    return (PlatHttpResult){status, 0, strlen(body)};
}

PlatHttpResult plat_http(const char *method, const char *url, const char *bearer, const char *json, char *out, size_t cap, int ms) {
    (void)ms;
    CHECK(!strncmp(url, "https://id.example/identity/v1/", 31));
    const char *path = url + 31;
    const size_t n = strlen(S.log);
    snprintf(S.log + n, sizeof S.log - n, "%s %s%s%s\n", method, path, json ? " " : "", json ? json : "");
    if (S.offline) return answer(out, cap, 0, "");
    if (!strcmp(path, "discord/oauth/begin")) {
        if (S.begin_status) return answer(out, cap, S.begin_status, S.in_says ? S.in_says : "{\"error\":{\"code\":\"APP_PAUSED\",\"message\":\"This app is paused.\"}}");
        return answer(out, cap, 200, "{\"code\":\"K7Q2M9XD\",\"shownCode\":\"K7Q2-M9XD\",\"url\":\"https://id.example/link?code=K7Q2M9XD\","
                                     "\"pollToken\":\"tok\",\"expiresIn\":600,\"interval\":2}");
    }
    if (!strcmp(path, "discord/oauth/poll")) {
        if (S.polls-- > 0) return answer(out, cap, S.polls == 1 ? 0 : 200, S.polls ? "{\"state\":\"waiting\"}" : "{\"state\":\"confirming\"}");
        return answer(out, cap, 200, S.final);
    }
    if (!strcmp(path, "discord/oauth/finish")) {
        if (S.deny_name-- > 0) return answer(out, cap, 409, "{\"error\":{\"code\":\"NAME_REGISTERED\",\"message\":\"That gamertag is taken.\"}}");
        return answer(out, cap, 200, "{\"state\":\"done\",\"name\":\"New One\",\"pin\":\"123456\",\"created\":true}");
    }
    if (!strcmp(path, "presence") && S.in_status && !strcmp(method, "POST")) return answer(out, cap, S.in_status, S.in_says ? S.in_says : "{}");
    if (!strcmp(path, "presence") && S.says_uid && !strcmp(method, "POST")) return answer(out, cap, 200, "{\"token\":\"bearer1\",\"uid\":\"" UID "\"}");
    if (!strcmp(path, "presence") && !strcmp(method, "POST")) return answer(out, cap, 200, strstr(json, KEY_PLAY) ? "{\"token\":\"bearer1\",\"name\":\"X\",\"onlyPlays\":true,\"onlyGame\":null}"
                                                            : "{\"token\":\"bearer1\",\"name\":\"X\"}");
    CHECK(bearer && !strcmp(bearer, "bearer1"));
    if (!strcmp(path, "play-keys") && S.app_status) return answer(out, cap, S.app_status, S.app_status == 403 ? "{\"error\":{\"code\":\"APP_UNKNOWN\",\"message\":\"No such app.\"}}" : "{}");
    if (!strcmp(path, "play-keys"))
        return S.trade_fails ? answer(out, cap, 503, "{}") : answer(out, cap, 201, "{\"id\":\"89abcdef\",\"key\":\"" KEY_PLAY "\",\"game\":null}");
    return answer(out, cap, 204, "");
}

static void changed(const SignState *s, void *user) {
    (void)user;
    if (S.nsteps < 40 && (!S.nsteps || S.steps[S.nsteps - 1] != s->step)) S.steps[S.nsteps++] = s->step;
    S.last = *s;
}

static int choose(const char *suggested, const char *error, char name[64], void *user) {
    (void)user;
    CHECK(S.asked ? !strcmp(error, "That gamertag is taken.") : !strcmp(suggested, "new_one") && !error[0]);
    S.asked++;
    snprintf(name, 64, "New \"One\"");
    return S.asked < 5;
}

static int wait_(int ms, void *user) {
    (void)user;
    CHECK(ms == 2000);
    return !S.stop_after || ++S.waits < S.stop_after;
}

static int sign(const char *app_key) {
    const SignCalls c = {"https://id.example", app_key, changed, choose, wait_, NULL};
    return sign_in(&c);
}

static int card_has(const char *text) {
    char *t = fsx_read(at("config/infinity/accounts.dat"), 1 << 16, NULL);
    const int ok = t && strstr(t, text);
    free(t);
    return ok;
}

static void test_account(void) {
    Account a;
    // A server with apps answers with a play key at once.
    fresh("sign");
    memset(&S, 0, sizeof S);
    S.polls = 3;
    S.final = "{\"state\":\"done\",\"name\":\"Player One\",\"playKey\":\"" KEY_PLAY "\",\"created\":false}";
    CHECK(sign("app_console_1") == 1);
    CHECK(strstr(S.log, "begin {\"device\":\"Switch\",\"appKey\":\"app_console_1\"}") && !strstr(S.log, "POST play-keys"));
    CHECK(S.nsteps == 4 && S.steps[1] == SIGN_WAITING && S.steps[2] == SIGN_CONFIRMING && S.steps[3] == SIGN_DONE);
    CHECK(account_load("https://id.example", &a) == 1 && !strcmp(a.name, "Player One") && !strcmp(a.key, KEY_PLAY));
    CHECK(account_load("https://other.example", &a) == 0);
    CHECK(sign_out("https://id.example") == 1 && strstr(S.log, "DELETE play-keys/89abcdef"));
    CHECK(account_load("https://id.example", &a) == 0 && !fsx_kind(at("config/infinity/accounts.dat")));

    // The account's id, which games ask for, from a sign-in. Asked once, then kept.
    char login[300];
    fresh("uid");
    memset(&S, 0, sizeof S);
    memset(&a, 0, sizeof a);
    strcpy(a.name, "PlayerOne");
    strcpy(a.key, KEY_PLAY);
    CHECK(!account_login(&a, login, sizeof login) && account_save("https://id.example", &a) == 1 && !card_has(".uid="));
    CHECK(!account_uid("https://id.example", &a) && !a.uid[0] && strstr(S.log, "DELETE presence"));
    S.says_uid = 1, S.log[0] = 0;
    CHECK(account_uid("https://id.example", &a) == 1 && !strcmp(a.uid, UID) && strstr(S.log, "DELETE presence"));
    S.log[0] = 0;
    CHECK(account_load("https://id.example", &a) == 1 && !strcmp(a.uid, UID) && !strcmp(a.key, KEY_PLAY));
    CHECK(account_uid("https://id.example", &a) == 1 && !S.log[0]);
    CHECK(account_login(&a, login, sizeof login) && !strcmp(login, "v=1\nname=PlayerOne\nkey=" KEY_PLAY "\nuid=" UID "\n#end\n"));
    CHECK(!account_login(&a, login, 40));
    S.offline = 1, a.uid[0] = 0;
    CHECK(!account_uid("https://id.example", &a));
    strcpy(a.uid, UID);

    // Whether Infinity still takes this console's key, and what the player can do when it doesn't.
    memset(&S, 0, sizeof S);
    CHECK(account_check("https://id.example", &a, login, sizeof login) == ACCOUNT_GOOD && !login[0] && strstr(S.log, "DELETE presence"));
    static const struct { int status; const char *body, *says; AccountSays is; } answers[] = {
        {401, "{\"error\":{\"code\":\"PIN_WRONG\",\"message\":\"wrong PIN\"}}", "Sign out here", ACCOUNT_REFUSED},
        {403, "{\"error\":{\"code\":\"PRIVACY_REQUIRED\",\"message\":\"accept it first\"}}", "infinitymp.dev/me/account", ACCOUNT_REFUSED},
        {403, "{\"error\":{\"code\":\"APP_PAUSED\",\"message\":\"Online play is paused for now.\"}}", "Online play is paused for now.", ACCOUNT_REFUSED},
        {403, "nonsense", "(403)", ACCOUNT_REFUSED}, {429, NULL, "", ACCOUNT_SILENT}, {500, NULL, "", ACCOUNT_SILENT}, {200, NULL, "", ACCOUNT_SILENT}};
    for (size_t i = 0; i < sizeof answers / sizeof *answers; i++) {
        S.in_status = answers[i].status, S.in_says = answers[i].body, S.log[0] = 0;
        CHECK(account_check("https://id.example", &a, login, sizeof login) == answers[i].is && (answers[i].says[0] ? strstr(login, answers[i].says) != NULL : !login[0]) && !strstr(S.log, "DELETE"));
    }
    S.offline = 1;
    CHECK(account_check("https://id.example", &a, login, sizeof login) == ACCOUNT_SILENT && !login[0]);

    // A key for one app of the list. The player's own never stands in for it.
    char key[128];
    memset(&S, 0, sizeof S);
    strcpy(a.name, "PlayerOne");
    strcpy(a.key, KEY_DEVICE);
    CHECK(account_app_key("https://id.example", &a, "examplemp", 1, key, login, sizeof login) == KEY_OK && strstr(S.log, "POST play-keys {\"game\":\"examplemp\",\"testing\":true}"));
    CHECK(account_app_key("https://id.example", &a, "examplemp", 0, key, login, sizeof login) == KEY_OK && !strcmp(key, KEY_PLAY));
    CHECK(strstr(S.log, "POST play-keys {\"game\":\"examplemp\"}") && strstr(S.log, "DELETE presence") && !strcmp(a.key, KEY_DEVICE));
    static const struct { int status; const char *says; AppKey is; } refused[] = {{404, "(404)", KEY_REFUSED}, {422, "(422)", KEY_REFUSED}, {403, "No such app.", KEY_REFUSED},
                                                                                   {500, "(500)", KEY_FAILED}, {429, "(429)", KEY_FAILED}, {401, "(401)", KEY_FAILED}};
    for (int i = 0; i < 6; i++) {
        S.app_status = refused[i].status, S.log[0] = 0;
        CHECK(account_app_key("https://id.example", &a, "examplemp", i & 1, key, login, sizeof login) == refused[i].is && !key[0] && strstr(login, refused[i].says) && strstr(S.log, "DELETE presence"));
    }
    S.app_status = 0, S.offline = 1;
    CHECK(account_app_key("https://id.example", &a, "examplemp", 1, key, login, sizeof login) == KEY_FAILED && !key[0] && strstr(login, "internet"));

    // The Identity Provider's two names are one account, kept under the first name's hash.
    fresh("sign");
    snprintf(a.name, sizeof a.name, "Player One");
    snprintf(a.key, sizeof a.key, "%s", KEY_PLAY);
    a.uid[0] = 0;
    CHECK(account_save("https://ID.infinitymp.dev", &a) == 1 && card_has("\nacct.5ef74f6346ff87f9.pin=" KEY_PLAY "\n"));
    CHECK(account_load("https://id.anarqz.dev", &a) == 1 && account_load("https://id.infinitymp.dev", &a) == 1);
    CHECK(account_load("https://id.infinitymp.dev.example", &a) == 0);

    // Each network has its own account: signing in to one or out of it leaves the other's as it was.
    static const char *const live = "https://id.infinitymp.dev", *const file = "config/infinity/accounts.dat";
    fresh("two");
    memset(&S, 0, sizeof S);
    strcpy(a.name, "Player One");
    strcpy(a.key, KEY_DEVICE);
    strcpy(a.uid, UID);
    CHECK(account_save(live, &a) == 1);
    char *before = fsx_read(at(file), 1 << 16, NULL);
    CHECK(account_load("https://id.example", &a) == 0);
    S.final = "{\"state\":\"done\",\"name\":\"Player Two\",\"playKey\":\"" KEY_PLAY "\",\"created\":false}";
    for (int i = 0; i < 2; i++) CHECK(sign("app_console_1") == 1);   // the second replaces the first
    char *both = fsx_read(at(file), 1 << 16, NULL), *once = both ? strstr(both, KEY_PLAY) : NULL;
    CHECK(once && !strstr(once + 1, KEY_PLAY));
    free(both);
    CHECK(account_load("https://id.example", &a) == 1 && !strcmp(a.name, "Player Two") && !strcmp(a.key, KEY_PLAY));
    CHECK(account_load(live, &a) == 1 && !strcmp(a.name, "Player One") && !strcmp(a.key, KEY_DEVICE) && !strcmp(a.uid, UID));
    CHECK(sign_out("https://id.example") == 1 && !card_has(KEY_PLAY) && !card_has("Player Two") && account_load("https://id.example", &a) == 0);
    char *after = fsx_read(at(file), 1 << 16, NULL);
    CHECK(before && after && !strcmp(before, after));
    free(before);
    free(after);
    CHECK(account_load(live, &a) == 1);
    // The card has no room for the file without this account: all of it goes, for the key must not stay.
    memset(&S, 0, sizeof S);
    Account two = {.name = "Player Two", .key = KEY_PLAY};
    CHECK(account_save("https://id.example", &two) == 1);
    put("config/infinity/accounts.dat.new/in-the-way", "x");
    CHECK(sign_out("https://id.example") == 1 && !fsx_kind(at(file)) && account_load("https://id.example", &two) == 0);
#ifdef _WIN32
    // Or it doesn't let go of the file at all: then the player is told, whatever the server says. An open file can't be deleted on Windows.
    fresh("kept");
    two = (Account){.name = "Player Two", .key = KEY_PLAY};
    CHECK(account_save("https://id.example", &two) == 1);
    FILE *held = fopen(at(file), "rb");
    CHECK(held && sign_out("https://id.example") == -1 && account_load("https://id.example", &two) == 1);
    if (held) fclose(held);
    CHECK(sign_out("https://id.example") == 1 && account_load("https://id.example", &two) == 0);
#endif
    a.uid[0] = 0;

    // One without apps: the strong key is traded and never reaches the card.
    fresh("sign");
    memset(&S, 0, sizeof S);
    S.final = "{\"state\":\"done\",\"name\":\"Player One\",\"deviceKey\":\"" KEY_DEVICE "\",\"created\":false}";
    CHECK(sign("") == 1 && strstr(S.log, "POST play-keys {}") && strstr(S.log, "DELETE presence"));
    CHECK(card_has(KEY_PLAY) && !card_has(KEY_DEVICE));

    // The trade fails: nothing kept, and the console's own key is taken off the account.
    fresh("sign");
    memset(&S, 0, sizeof S);
    S.trade_fails = 1;
    S.final = "{\"state\":\"done\",\"name\":\"Player One\",\"deviceKey\":\"" KEY_DEVICE "\",\"created\":false}";
    CHECK(sign("") == 0 && S.last.step == SIGN_FAILED && S.last.error[0] && strstr(S.log, "DELETE devices/0123abcd"));
    CHECK(!fsx_kind(at("config/infinity/accounts.dat")));

    // A new player, whose first choice is taken.
    fresh("sign");
    memset(&S, 0, sizeof S);
    S.deny_name = 1;
    S.final = "{\"state\":\"choose\",\"suggested\":\"new_one\",\"discordName\":\"New\"}";
    CHECK(sign("") == 1 && S.asked == 2 && !strcmp(S.last.pin, "123456") && strstr(S.log, "\"name\":\"New \\\"One\\\"\""));
    CHECK(card_has(KEY_PLAY) && !card_has("123456"));

    // A key that a test build kept before the network had play keys: signing out ends that one.
    fresh("sign");
    memset(&S, 0, sizeof S);
    strcpy(a.name, "Player One");
    strcpy(a.key, KEY_DEVICE);
    CHECK(account_save("https://id.example", &a) == 1);
    CHECK(sign_out("https://id.example") == 1 && strstr(S.log, "DELETE devices/0123abcd") && !strstr(S.log, "DELETE play-keys"));
    CHECK(!fsx_kind(at("config/infinity/accounts.dat")));

    // Refused before the player scans anything.
    fresh("sign");
    memset(&S, 0, sizeof S);
    S.begin_status = 403;
    CHECK(sign("app_x") == 0 && !strcmp(S.last.error, "This app is paused."));
    static const char *const old[] = {"APP_UNKNOWN", "APP_KEY_ENDED", "APP_REQUIRED"};
    for (size_t i = 0; i < sizeof old / sizeof *old; i++) {
        char says[120];
        snprintf(says, sizeof says, "{\"error\":{\"code\":\"%s\",\"message\":\"This game is too old.\"}}", old[i]);
        S.in_says = says;
        CHECK(sign("app_x") == 0 && !strcmp(S.last.error, "Infinity doesn't know this version of the app. Get the newest one from infinitymp.dev."));
    }
    memset(&S, 0, sizeof S);
    S.offline = 1;
    CHECK(sign("") == 0 && strstr(S.last.error, "internet"));
    memset(&S, 0, sizeof S);
    S.final = "{\"state\":\"failed\",\"code\":\"CANCELLED\",\"message\":\"The sign-in was cancelled.\"}";
    CHECK(sign("") == 0 && !strcmp(S.last.error, "The sign-in was cancelled."));
    memset(&S, 0, sizeof S);
    S.polls = 1000;
    CHECK(sign("") == 0 && strstr(S.last.error, "ran out") && S.polls == 700);
    memset(&S, 0, sizeof S);
    S.polls = 1000;
    S.stop_after = 3;
    CHECK(sign("") == 0 && S.last.step == SIGN_FAILED && !S.last.error[0]);
}

// The power goes at each step of a change to the accounts, and to the community mods that the player agreed to. What was there before stays, and doing
// it again works.
static const char k_live[] = "https://id.infinitymp.dev", k_here[] = "https://id.example";
static Account g_two = {.name = "Player Two", .key = KEY_PLAY};
static void save_it(What what) { (void)what, account_save(k_here, &g_two); }
static void forget_it(What what) { (void)what, account_forget(k_here); }
static void agree_to_it(What what) { (void)what, list_agree("secondmp", "Two"); }

static void test_state_cuts(void) {
    static void (*const doing[])(What) = {save_it, forget_it, agree_to_it};
    const Account one = {.name = "Player One", .key = KEY_DEVICE, .uid = UID};
    Account a;
    int points = 0;
    for (int i = 0; i < 3; i++)
        for (int where = 1, was_cut = 1; was_cut; where++, points++) {
            fresh("state");
            CHECK(account_save(k_live, &one) == 1 && list_agree("firstmp", "One") && (i != 1 || account_save(k_here, &g_two) == 1));
            was_cut = cut(doing[i], DO_INSTALL, where);
            for (int again = 0; again < 2; again++) {
                CHECK(account_load(k_live, &a) == 1 && !strcmp(a.name, one.name) && !strcmp(a.key, one.key) && !strcmp(a.uid, one.uid) && list_agreed("firstmp", "One"));
                if (!again) doing[i](DO_INSTALL);
            }
            CHECK(account_load(k_here, &a) == (i == 0) && list_agreed("secondmp", "Two") == (i == 2));
        }
    CHECK(points > 9);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef _WIN32
    _setmaxstdio(8192);   // each power cut leaves its zip open
#endif
    test_install();
    test_patch();
    test_rules();
    test_list();
    test_names();
    test_server();
    test_account();
    test_state_cuts();
    test_power_cuts();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
