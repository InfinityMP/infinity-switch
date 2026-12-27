// SPDX-License-Identifier: AGPL-3.0-or-later
#include "seal.h"

#include "names.h"
#include "updater/upd_crypto.h"

#include <stdio.h>
#include <string.h>

// More than one while the key is being changed: the new one comes in beside the old one, which leaves once everything is sealed anew.
static const char *const keys[] = {INF_SEAL_KEYS};

#define DIGITS "0123456789"
#define SMALL "abcdefghijklmnopqrstuvwxyz"
#define LARGE "ABCDEFGHIJKLMNOPQRSTUVWXYZ"

static int only(const char *s, size_t least, size_t most, const char *letters) {
    const size_t n = strlen(s);
    return n >= least && n <= most && strspn(s, letters) == n;
}

// Nothing in a field can pass for another line or part of the text.
static int plain(const char *app, const char *version, const char *hash, int64_t size, const char *target) {
    return strlen(app) >= 3 && names_id_ok(app) && only(version, 1, 47, SMALL LARGE DIGITS ".-") && only(hash, 64, 64, "abcdef" DIGITS) && only(target, 1, 24, SMALL LARGE DIGITS "-") && size >= 0;
}

int seal_by(const char *key, const char *app, const char *version, const char *hash, int64_t size, const char *target, const char *seal) {
    char text[320];
    uint8_t k[33], s[65];
    if (!plain(app, version, hash, size, target)) return 0;
    const int n = snprintf(text, sizeof text, "infinity seal 1\nswitch\n%s\n%s\n%s  %lld  %s\n", app, version, hash, (long long)size, target);
    return n > 0 && (size_t)n < sizeof text && only(seal, 86, 86, SMALL LARGE DIGITS "-_") && upd_b64url_decode(key, k, sizeof k) == 32 && upd_b64url_decode(seal, s, sizeof s) == 64 &&
           upd_ed25519_verify(k, text, (size_t)n, s);
}

int seal_ok(const char *app, const char *version, const char *hash, int64_t size, const char *target, const char *seal) {
    for (size_t i = 0; i < sizeof keys / sizeof *keys; i++)
        if (seal_by(keys[i], app, version, hash, size, target, seal)) return 1;
    return 0;
}

int seal_passes(const char *app, const char *version, const char *hash, int64_t size, const char *target, const char *seal) {
    if (!seal[0] && !(INF_SEAL_NEEDED)) return plain(app, version, hash, size, target);
    return seal_ok(app, version, hash, size, target, seal);
}
