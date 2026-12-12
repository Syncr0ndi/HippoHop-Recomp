/* First-run setup: copy the game's files from the player's own disc image into
 * <exe folder>/assets/hippohop, and check them on every launch. */
#pragma once
#include <stddef.h>

/* Copies the HIPPOHOP folder of `iso_path` to `dest`. Returns 1 on success, else 0 with `err`. */
int setup_from_iso(const char *iso_path, const char *dest, char *err, size_t errlen);
/* optional: called before each file is copied (bytes done of total) and once at the end */
extern void (*setup_progress)(unsigned long long done, unsigned long long total, const char *name);
/* Checks the files listed in dest/setup.txt are present with the right sizes. */
int setup_check(const char *dest, char *err, size_t errlen);
/* Release flow with dialogs (welcome, file picker, errors). `base` ends with a slash.
 * Fills `game_dir`; returns 1 when the game can start, 0 if the player quit. */
int launcher_prepare(const char *base, int argc, char **argv, char *game_dir, size_t len);
