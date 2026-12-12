/* First-run setup window (Win32). `assets` is the folder to fill; `reason` is NULL on the first
 * run, or why the existing files can't be used. Returns 1 when the files are set up and the
 * player pressed Play, 0 if they quit. */
#pragma once
int launcher_window(const char *assets, const char *reason);
