/* UTF-8 file paths on every platform (Windows needs the wide-character API for non-ASCII names). */
#include "u8file.h"
#ifdef _WIN32
#include <windows.h>
#include <stdlib.h>

static wchar_t *widen(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
FILE *u8fopen(const char *path, const char *mode) {
    wchar_t *wp = widen(path), *wm = widen(mode);
    FILE *f = (wp && wm) ? _wfopen(wp, wm) : NULL;
    free(wp); free(wm);
    return f;
}
int u8mkdir(const char *path) {
    wchar_t *wp = widen(path);
    int ok = wp && (CreateDirectoryW(wp, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(wp);
    return ok;
}
int u8rename(const char *from, const char *to) {
    wchar_t *a = widen(from), *b = widen(to);
    int ok = a && b && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
    free(a); free(b);
    return ok;
}
#else
#include <stdio.h>
#include <sys/stat.h>
#include <errno.h>
FILE *u8fopen(const char *path, const char *mode) { return fopen(path, mode); }
int u8mkdir(const char *path) { return mkdir(path, 0755) == 0 || errno == EEXIST; }
int u8rename(const char *from, const char *to) { return rename(from, to) == 0; }
#endif
