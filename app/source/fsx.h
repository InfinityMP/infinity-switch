// SPDX-License-Identifier: AGPL-3.0-or-later
// Small file helpers for the app. Everything written is read back and compared, because an SD card can lie.
#ifndef INF_FSX_H
#define INF_FSX_H

#include <stddef.h>

enum { FSX_PATH = 512 };

// Called before every change to the disk. The tests stop the program there, as a power cut would.
extern void (*fsx_step)(void);

int fsx_kind(const char *path);                                   // 0 nothing there, 1 a file, 2 a folder
char *fsx_read(const char *path, size_t max, size_t *n);          // malloc'd, NUL-terminated; NULL on failure
int fsx_write(const char *path, const void *data, size_t n);      // 1 when it is on the disk as given
int fsx_hash(const char *path, char hex[65]);                     // SHA-256, lower case
int fsx_copy(const char *from, const char *to, const char *hash); // 1 when `to` now has that hash
int fsx_move(const char *from, const char *to);                   // `to` must not exist
int fsx_remove(const char *path);                                 // 1 when nothing is there afterwards
int fsx_mkdirs(const char *path);                                 // the folders above path
int fsx_rmdir(const char *path);                                  // only an empty folder

// A small text file replaced in one go: <path>.new is written first. After a power cut fsx_state_read finds either the old
// text or the new one, never half of it.
int fsx_state_write(const char *path, const char *text);
char *fsx_state_read(const char *path, size_t max);
int fsx_state_remove(const char *path);

#endif
