// SPDX-License-Identifier: AGPL-3.0-or-later
// The second yes to a patch of Infinity's list, for when Infinity approves patches. The first one is a row in a server's database, and whoever
// gets into that server could write one. So the owner also signs every approved file with a key that is on no server, and this app has the
// public half built in (tools/build_app.py). The documentation of Infinity's Identity, "The seal", has the format.
// For now Infinity approves nothing, and SEAL_NEEDED in tools/build_app.py is off: a patch without a seal is taken too.
#ifndef INF_SEAL_H
#define INF_SEAL_H

#include <stdint.h>

// Whether `seal` is a good one for this file, by one of the keys in this build. target: the game, in the same letters as the list has it.
int seal_ok(const char *app, const char *version, const char *hash, int64_t size, const char *target, const char *seal);
// The same, and also yes to a patch without a seal ("") while none is needed. Its fields still have to be ones that could be sealed.
int seal_passes(const char *app, const char *version, const char *hash, int64_t size, const char *target, const char *seal);
int seal_by(const char *key, const char *app, const char *version, const char *hash, int64_t size, const char *target, const char *seal);

#endif
