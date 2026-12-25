// SPDX-License-Identifier: AGPL-3.0-or-later
// The console's side: sys.h, mod-core's plat_http.h, and main.
#include "app.h"
#include "dns.h"
#include "plat_http.h"
#include "sys.h"
#include "ui.h"

#include <switch.h>

#include <arpa/inet.h>

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static PadState g_pad;
static PlFontData g_font;

const char *sys_root(void) { return "sdmc:"; }

void sys_log(const char *format, ...) {
    static Mutex lock;
    static int started;
    va_list list;
    mutexLock(&lock);
    FILE *f = fopen("sdmc:/config/infinity/app.log", started ? "a" : "w");
    if (f) {
        started = 1;
        fprintf(f, "%u ", (unsigned)(armTicksToNs(armGetSystemTick()) / 1000000));
        va_start(list, format);
        vfprintf(f, format, list);
        va_end(list);
        fputc(10, f);
        fclose(f);
    }
    mutexUnlock(&lock);
}

void sys_info(SysInfo *out) {
    memset(out, 0, sizeof *out);
    const u32 v = hosversionGet();
    snprintf(out->firmware, sizeof out->firmware, "%u.%u.%u", HOSVER_MAJOR(v), HOSVER_MINOR(v), HOSVER_MICRO(v));
    out->is_atmosphere = hosversionIsAtmosphere();
    snprintf(out->atmosphere, sizeof out->atmosphere, "no Atmosph\xC3\xA8re");
    u64 value = 0;
    // Atmosphère's own configuration items: 65000 its version, 65007 whether an emuMMC runs.
    if (out->is_atmosphere && R_SUCCEEDED(splInitialize())) {
        if (R_SUCCEEDED(splGetConfig((SplConfigItem)65000, &value)))
            snprintf(out->atmosphere, sizeof out->atmosphere, "Atmosph\xC3\xA8re %u.%u.%u", (unsigned)(value >> 56 & 255),
                     (unsigned)(value >> 48 & 255), (unsigned)(value >> 40 & 255));
        if (R_SUCCEEDED(splGetConfig((SplConfigItem)65007, &value))) out->emummc = value != 0;
        splExit();
    }
    sys_log("system: firmware %s, %s, emuMMC %d, started as %d", out->firmware, out->atmosphere, out->emummc, (int)appletGetAppletType());
}

int sys_games(SysGame *out, int max) {
    Result r = nsInitialize();
    if (R_FAILED(r)) {
        sys_log("games: ns doesn't open: 0x%x", r);
        return -1;
    }
    int n = 0;
    NsApplicationControlData *c = malloc(sizeof *c);
    NsApplicationRecord record;
    for (s32 at = 0, got = 0; c && n < max; at++) {
        r = nsListApplicationRecord(&record, 1, at, &got);
        if (R_FAILED(r)) sys_log("games: the list stops at %d: 0x%x", at, r);
        if (R_FAILED(r) || got < 1) break;
        u64 size = 0;
        NacpLanguageEntry *entry = NULL;
        memset(c, 0, sizeof *c);
        r = nsGetApplicationControlData(NsApplicationControlSource_Storage, record.application_id, c, sizeof *c, &size);
        const int known = R_SUCCEEDED(r) && size >= sizeof c->nacp;
        SysGame *g = &out[n];
        memset(g, 0, sizeof *g);
        snprintf(g->title, sizeof g->title, "%016lX", record.application_id);
        if (!known) {
            // Listed all the same: a game that is missing here would be a riddle.
            sys_log("games: %s gives no details: 0x%x, %u bytes", g->title, r, (unsigned)size);
            snprintf(g->name, sizeof g->name, "%s", g->title);
            snprintf(g->version, sizeof g->version, "unknown");
            n++;
            continue;
        }
        if (R_SUCCEEDED(nsGetApplicationDesiredLanguage(&c->nacp, &entry)) && entry) snprintf(g->name, sizeof g->name, "%s", entry->name);
        if (!g->name[0]) snprintf(g->name, sizeof g->name, "%s", g->title);
        snprintf(g->version, sizeof g->version, "%s", c->nacp.display_version);
        const size_t icon = size - sizeof c->nacp;
        if (icon && icon <= sizeof c->icon && (g->icon = malloc(icon))) {
            memcpy(g->icon, c->icon, icon);
            g->icon_size = icon;
        }
        sys_log("games: %s version %s, picture %u bytes", g->title, g->version, (unsigned)icon);
        n++;
    }
    free(c);
    nsExit();
    return n;
}

int sys_game_running(const char *title) {
    u64 pid = 0, mine = 0, program = 0;
    int running = 0;
    if (R_FAILED(pmdmntInitialize())) return 0;
    // The Homebrew Menu can be started in place of a game: then the "game" is this app itself.
    if (R_SUCCEEDED(pmdmntGetApplicationProcessId(&pid)) && R_SUCCEEDED(svcGetProcessId(&mine, CUR_PROCESS_HANDLE)) && pid != mine &&
        R_SUCCEEDED(pminfoInitialize())) {
        running = R_SUCCEEDED(pminfoGetProgramId(&program, pid)) && program == strtoull(title, NULL, 16);
        pminfoExit();
    }
    pmdmntExit();
    return running;
}

void sys_busy(int on) {
    if (on) appletLockExit();
    else appletUnlockExit();
}

int sys_keyboard(const char *title, const char *initial, char *out, size_t cap) {
    SwkbdConfig k;
    char text[500] = "";
    if (R_FAILED(swkbdCreate(&k, 0))) return 0;
    swkbdConfigMakePresetDefault(&k);
    swkbdConfigSetHeaderText(&k, title);
    swkbdConfigSetInitialText(&k, initial);
    swkbdConfigSetStringLenMax(&k, (u32)(cap - 1 < sizeof text - 1 ? cap - 1 : sizeof text - 1));
    const Result r = swkbdShow(&k, text, sizeof text);
    swkbdClose(&k);
    if (R_FAILED(r) || !text[0]) return 0;
    snprintf(out, cap, "%s", text);
    return 1;
}

unsigned sys_keys(int *quit) {
    static const struct { u64 from; unsigned to; } map[] = {
        {HidNpadButton_A, KEY_A}, {HidNpadButton_B, KEY_B}, {HidNpadButton_X, KEY_X}, {HidNpadButton_Y, KEY_Y},
        {HidNpadButton_AnyUp, KEY_UP}, {HidNpadButton_AnyDown, KEY_DOWN}, {HidNpadButton_Plus, KEY_PLUS}, {HidNpadButton_Minus, KEY_MINUS},
        {HidNpadButton_L, KEY_L}, {HidNpadButton_R, KEY_R},
    };
    unsigned out = 0;
    padUpdate(&g_pad);
    const u64 down = padGetButtonsDown(&g_pad);
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (down & map[i].from) out |= map[i].to;
    *quit = !appletMainLoop();
    return out;
}

uint8_t *sys_font(size_t *n) {
    if (R_FAILED(plGetSharedFontByType(&g_font, PlSharedFontType_Standard))) return NULL;
    *n = g_font.size;
    return g_font.address;
}

// ---- finding a server by its name (dns.h). A console may have a name server set that doesn't exist, which keeps it away from
// Nintendo. So the app asks the player's router and public ones itself, for the servers that it talks to. Returns 0 without an answer.
static u32 ask_for(const char *host) {
    unsigned char question[300], answer[DNS_ROOM];
    u16 id = 0;
    u32 ip, mask, router = 0, dns, dns2, found = 0;
    randomGet(&id, sizeof id);
    const unsigned size = dns_question(host, id, question, sizeof question);
    const int fd = size ? socket(AF_INET, SOCK_DGRAM, 0) : -1;
    if (fd < 0) return 0;
    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        if (R_FAILED(nifmGetCurrentIpConfigInfo(&ip, &mask, &router, &dns, &dns2))) router = 0;
        nifmExit();
    }
    for (int turn = 0; !found && turn < 150; turn++) {   // 3 s, and asked again every second
        if (turn % 50 == 0) {
            struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(DNS_PORT), .sin_addr.s_addr = router};
            if (router) sendto(fd, question, size, 0, (struct sockaddr *)&to, sizeof to);
            for (size_t i = 0; i < DNS_PUBLIC; i++) {
                to.sin_port = htons(dns_public[i].port), to.sin_addr.s_addr = htonl(dns_public[i].ip);
                sendto(fd, question, size, 0, (struct sockaddr *)&to, sizeof to);
            }
        }
        const ssize_t n = recv(fd, answer, sizeof answer, MSG_DONTWAIT);
        if (n > 0) found = dns_address(question, size, answer, (unsigned)n);
        else svcSleepThread(20000000);
    }
    close(fd);
    return found;
}

// What curl needs to go to `url` without looking up a name: "<host>:<port>:<ip>". NULL: it has no name, or nobody knows it.
static struct curl_slist *place_of(const char *url) {
    static Mutex lock;
    static char known[256];
    static u32 at;
    static u64 since;
    const int secure = !strncmp(url, "https://", 8);
    const char *host = url + (secure ? 8 : 7);
    const size_t length = strcspn(host, ":/?#@");
    char name[254], text[300];
    if ((!secure && strncmp(url, "http://", 7)) || !length || length >= sizeof name || host[length] == '@' || host[0] == '[') return NULL;
    snprintf(name, sizeof name, "%.*s", (int)length, host);
    if (strspn(name, "0123456789.") == length) return NULL;
    const int port = host[length] == ':' ? atoi(host + length + 1) : secure ? 443 : 80;
    mutexLock(&lock);
    const u64 now = armTicksToNs(armGetSystemTick()) / 1000000000;
    if (!at || strcmp(known, name) || now - since > 60) {
        at = ask_for(name), since = now;
        snprintf(known, sizeof known, "%s", name);
        sys_log("web: %s %s", name, at ? "found" : "isn't known to any name server");
    }
    const u32 ip = at;
    mutexUnlock(&lock);
    if (!ip) return NULL;
    snprintf(text, sizeof text, "%s:%d:%u.%u.%u.%u", name, port, (unsigned)(ip >> 24), (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255), (unsigned)(ip & 255));
    return curl_slist_append(NULL, text);
}

// ---- how far a server is
static u64 now_us(void) { return armTicksToNs(armGetSystemTick()) / 1000; }

static int connect_ms(u32 ip, int port) {   // in 1/10 ms, -1 without an answer
    const struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons((u16)port), .sin_addr.s_addr = htonl(ip)};
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    int took = -1;
    if (fd < 0) return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    const u64 began = now_us();
    int open = !connect(fd, (const struct sockaddr *)&to, sizeof to);
    // The console serves only a few calls that wait at a time, so nobody waits in one: that would count as distance.
    for (int going = !open && errno == EINPROGRESS; going && now_us() - began < 2000000;) {
        struct pollfd p = {.fd = fd, .events = POLLOUT};
        if (poll(&p, 1, 0) > 0) {
            int error = 0;
            socklen_t size = sizeof error;
            open = !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) && !error && !(p.revents & (POLLERR | POLLHUP));
            going = 0;
        } else {
            svcSleepThread(500000);
        }
    }
    if (open) took = (int)((now_us() - began) / 100);
    close(fd);
    return took;
}

int sys_distance(const char *host, int port) {
    struct in_addr number;
    const u32 ip = inet_aton(host, &number) ? ntohl(number.s_addr) : ask_for(host);
    int t[3];
    for (int i = 0; i < 3; i++)
        if (!ip || (t[i] = connect_ms(ip, port)) < 0) return -1;
    const int low = t[0] < t[1] ? t[0] : t[1], high = t[0] < t[1] ? t[1] : t[0], middle = t[2] < low ? low : t[2] > high ? high : t[2];
    return middle < 10 ? 1 : (middle + 5) / 10;
}

// ---- the web, over the console's own TLS. It trusts the console's list of authorities and the ones of Infinity's servers
// (app/roots.pem), which an older console doesn't know. The checks are never turned off.
static _Thread_local char g_error[160];

const char *plat_http_error(void) { return g_error; }
void plat_http_set_logger(PlatHttpLogFn fn) { (void)fn; }

static CURL *prepare(const char *url, int timeout_ms, struct curl_slist **place) {   // `place` is freed after the handle
    CURL *h = curl_easy_init();
    if (!h) return NULL;
    curl_easy_setopt(h, CURLOPT_URL, url);
    if ((*place = place_of(url))) curl_easy_setopt(h, CURLOPT_RESOLVE, *place);
    curl_easy_setopt(h, CURLOPT_CAINFO, "romfs:/authorities.pem");
    curl_easy_setopt(h, CURLOPT_USERAGENT, NPLN_PRODUCT_ID "/" INF_VERSION);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, 10000L);
    if (timeout_ms) curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, (long)timeout_ms);
    curl_easy_setopt(h, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
    const long allowed = !strncmp(url, "https:", 6) ? CURLPROTO_HTTPS : CURLPROTO_HTTP;
    curl_easy_setopt(h, CURLOPT_PROTOCOLS, allowed);
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
    return h;
}

typedef struct {
    char *out;
    size_t cap, got;
    int retry_after;
} Sink;

static size_t to_memory(char *data, size_t size, size_t n, void *user) {
    Sink *s = user;
    const size_t len = size * n, room = s->cap - 1 - s->got, k = len < room ? len : room;
    memcpy(s->out + s->got, data, k);
    s->got += k;
    return len;
}

static size_t on_header(char *data, size_t size, size_t n, void *user) {
    if (size * n > 12 && !strncasecmp(data, "Retry-After:", 12)) ((Sink *)user)->retry_after = atoi(data + 12);
    return size * n;
}

PlatHttpResult plat_http(const char *method, const char *url, const char *bearer, const char *json, char *out, size_t cap, int timeout_ms) {
    PlatHttpResult r = {0};
    Sink sink = {out, cap, 0, 0};
    struct curl_slist *headers = NULL, *place = NULL;
    out[0] = 0;
    CURL *h = prepare(url, timeout_ms, &place);
    if (!h) return r;
    // A sign-in's answer is where it was asked for, so nothing secret follows a redirect.
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, method);
    if (json) headers = curl_slist_append(headers, "Content-Type: application/json");
    if (bearer) {
        char line[700];
        snprintf(line, sizeof line, "Authorization: Bearer %s", bearer);
        headers = curl_slist_append(headers, line);
        memset(line, 0, sizeof line);
    }
    if (json || !strcmp(method, "POST")) {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, json ? json : "");
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE, (long)(json ? strlen(json) : 0));
    }
    if (headers) curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, to_memory);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &sink);
    const CURLcode e = curl_easy_perform(h);
    out[sink.got] = 0;
    if (e == CURLE_OK) {
        long status = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
        r = (PlatHttpResult){(int)status, sink.retry_after, sink.got};
    } else {
        snprintf(g_error, sizeof g_error, "%s", curl_easy_strerror(e));
    }
    sys_log("web: %s %.*s -> curl %d, http %d", method, (int)strcspn(url, "?#"), url, (int)e, r.status);
    curl_easy_cleanup(h);
    curl_slist_free_all(headers);
    curl_slist_free_all(place);
    return r;
}

typedef struct {
    FILE *f;
    int64_t got, max;
    void (*progress)(int64_t, void *);
    void *user;
} File;

static size_t to_file(char *data, size_t size, size_t n, void *user) {
    File *f = user;
    f->got += (int64_t)(size * n);
    if (f->got > f->max || fwrite(data, 1, size * n, f->f) != size * n) return 0;   // curl stops
    if (f->progress) f->progress(f->got, f->user);
    return size * n;
}

int sys_download(const char *url, const char *path, int64_t max, void (*progress)(int64_t, void *), void *user, char *why, size_t cap) {
    File f = {0};
    CURLcode e = CURLE_OK;
    long status = 0;
    int closed = 0;
    char next[4096] = "";   // GitHub's have about 940 characters, and some hosts put a whole token into one
    // Git hosts send downloads on to another server. Each one's name has to be found first, so curl doesn't follow by itself.
    for (int hop = 0; hop < 6; hop++) {
        const char *from = next[0] ? next : url, *to = NULL;
        struct curl_slist *place = NULL;
        f = (File){fopen(path, "wb"), 0, max, progress, user};
        CURL *h = f.f ? prepare(from, 0, &place) : NULL;
        if (!h) {
            if (f.f) fclose(f.f);
            snprintf(why, cap, "The SD card can't be written.");
            return 0;
        }
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 100L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 20L);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, to_file);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &f);
        e = curl_easy_perform(h);
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(h, CURLINFO_REDIRECT_URL, &to);
        closed = !fclose(f.f);
        sys_log("download: %.*s -> curl %d, http %ld, %ld bytes", (int)strcspn(from, "?#"), from, (int)e, status, (long)f.got);
        const int on = e == CURLE_OK && status >= 300 && status < 400 && to && !strncmp(to, "https://", 8) && strlen(to) < sizeof next;
        char after[sizeof next] = "";
        if (on) snprintf(after, sizeof after, "%s", to);
        curl_easy_cleanup(h);
        curl_slist_free_all(place);
        if (!on) break;
        memcpy(next, after, sizeof next);
    }
    if (e == CURLE_OK && status == 200 && closed) return 1;
    if (e == CURLE_WRITE_ERROR) snprintf(why, cap, f.got > max ? "The download is larger than it should be." : "The SD card can't be written.");
    else if (e == CURLE_OK) snprintf(why, cap, "The website answered with an error (%ld).", status);
    else if (e == CURLE_COULDNT_RESOLVE_HOST) snprintf(why, cap, "The website can't be found. Check the console's internet connection.");
    else if (e == CURLE_PEER_FAILED_VERIFICATION || e == CURLE_SSL_CONNECT_ERROR)
        snprintf(why, cap, "The website's certificate isn't accepted. Check the console's date and time.");
    else snprintf(why, cap, "The website can't be reached: %s.", curl_easy_strerror(e));
    return 0;
}

// ----
int main(void) {
    const SocketInitConfig *sockets = socketGetDefaultInitConfig();
    const int net = R_SUCCEEDED(socketInitialize(sockets));
    int ok = 0;
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/infinity", 0777);
    sys_log("infinity " INF_VERSION);
    romfsInit();
    plInitialize(PlServiceType_User);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    SDL_Window *w = NULL;
    SDL_Renderer *r = NULL;
    size_t n = 0;
    if (!SDL_Init(SDL_INIT_VIDEO) && (w = SDL_CreateWindow("Infinity", 0, 0, UI_WIDTH, UI_HEIGHT, 0)) &&
        (r = SDL_CreateRenderer(w, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC))) {
        const uint8_t *font = sys_font(&n);
        ok = font && ui_init(r, font, n, "romfs:") && app_start();
    }
    if (!ok) sys_log("the screen doesn't start: window %d, renderer %d, font %u bytes: %s", w != NULL, r != NULL, (unsigned)n, SDL_GetError());
    if (ok) {
        int quit = 0;
        while (!quit) {
            const unsigned keys = sys_keys(&quit);
            if (!quit && !app_frame(keys, SDL_GetTicks())) quit = 1;
        }
        app_stop();
        ui_end();
    }
    if (r) SDL_DestroyRenderer(r);
    if (w) SDL_DestroyWindow(w);
    SDL_Quit();
    curl_global_cleanup();
    plExit();
    romfsExit();
    if (net) socketExit();
    return !ok;
}
