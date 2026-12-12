/* First-run setup from the player's disc image (.iso) and the launch-time check.
 *
 * First run: welcome -> Windows file picker -> read the ISO 9660 part of the image -> check it is
 * the Hippo Hop disc -> copy its HIPPOHOP folder to <exe>/assets/hippohop (each file written as
 * .tmp, then renamed) -> setup.txt with every file's size and CRC-32 -> "Setup complete".
 * Every launch: setup.txt's files must exist with the listed sizes.
 * The player's image is only read. Command line: hippohop.exe --setup <disc.iso> */
#include "setup.h"
#include "iso9660.h"
#include "u8file.h"
#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

#define TITLE "Hippo Hop"

static uint32_t crc32_of(const uint8_t *p, size_t n) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        t[i] = c;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

typedef struct { char name[64]; uint32_t size; } Entry;
typedef struct { Entry e[64]; int n; } List;
static void collect(void *ctx, const char *name, uint32_t size, int is_dir) {
    List *l = ctx;
    if (is_dir || l->n >= 64 || strlen(name) >= sizeof l->e[0].name) return;
    snprintf(l->e[l->n].name, sizeof l->e[0].name, "%s", name);
    l->e[l->n].size = size;
    l->n++;
}

/* the disc must hold the 7th Level player with its four libraries and the main script library */
static const char *const required[] = { "T&PHIPPC.EXE", "T&PHIPPC.BIN", "JUNGU02.DLL", "JUNGA02.DLL",
                                         "JUNGS02.DLL", "JUNGR02.DLL" };

int setup_from_iso(const char *iso_path, const char *dest, char *err, size_t errlen) {
    Iso iso;
    if (iso_open(&iso, iso_path)) { snprintf(err, errlen, "It is not a readable CD image (ISO 9660)."); return 0; }
    List l = { .n = 0 };
    if (iso_list(&iso, "HIPPOHOP", collect, &l) || !l.n) {
        iso_close(&iso);
        snprintf(err, errlen, "The image has no HIPPOHOP folder, so it is not the Hippo Hop disc.");
        return 0;
    }
    for (size_t i = 0; i < sizeof required / sizeof *required; i++) {
        int found = 0;
        for (int k = 0; k < l.n; k++) if (!_stricmp(l.e[k].name, required[i])) found = 1;
        if (!found) { iso_close(&iso); snprintf(err, errlen, "The file HIPPOHOP\\%s is missing.", required[i]); return 0; }
    }
    /* the main program must be the 16-bit "JUNGLE" module */
    uint32_t sz;
    uint8_t *exe = iso_read(&iso, "HIPPOHOP/T&PHIPPC.EXE", &sz);
    int ok_exe = exe && sz > 0x40 && exe[0] == 'M' && exe[1] == 'Z';
    if (ok_exe) {
        uint32_t ne = exe[0x3C] | exe[0x3D] << 8 | exe[0x3E] << 16 | (uint32_t)exe[0x3F] << 24;
        ok_exe = ne + 0x40 < sz && exe[ne] == 'N' && exe[ne + 1] == 'E';
        if (ok_exe) {
            uint16_t rn = (uint16_t)(exe[ne + 0x26] | exe[ne + 0x27] << 8);
            ok_exe = ne + rn + 7 < sz && exe[ne + rn] == 6 && !memcmp(exe + ne + rn + 1, "JUNGLE", 6);
        }
    }
    free(exe);
    if (!ok_exe) { iso_close(&iso); snprintf(err, errlen, "HIPPOHOP\\T&PHIPPC.EXE is not the Hippo Hop program."); return 0; }

    char path[1200], tmp[1210];
    snprintf(path, sizeof path, "%s", dest);
    for (char *s = path; *s; s++) if (*s == '/' || *s == '\\') { char c = *s; *s = 0; u8mkdir(path); *s = c; }
    u8mkdir(dest);
    snprintf(path, sizeof path, "%s/setup.txt", dest);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *list = u8fopen(tmp, "w");
    if (!list) { iso_close(&iso); snprintf(err, errlen, "Can't write to %s.", dest); return 0; }
    fprintf(list, "# Hippo Hop game files, copied from the player's disc. name size crc32\n");
    for (int k = 0; k < l.n; k++) {
        char src[100];
        snprintf(src, sizeof src, "HIPPOHOP/%s", l.e[k].name);
        uint8_t *data = iso_read(&iso, src, &sz);
        if (!data) { fclose(list); iso_close(&iso); snprintf(err, errlen, "Can't read HIPPOHOP\\%s from the image.", l.e[k].name); return 0; }
        char out[1200], outtmp[1210];
        snprintf(out, sizeof out, "%s/%s", dest, l.e[k].name);
        snprintf(outtmp, sizeof outtmp, "%s.tmp", out);
        FILE *f = u8fopen(outtmp, "wb");
        int ok = f && fwrite(data, 1, sz, f) == sz;
        if (f) ok = !fclose(f) && ok;
        if (ok) ok = u8rename(outtmp, out);
        if (!ok) {
            free(data); fclose(list); iso_close(&iso);
            snprintf(err, errlen, "Can't write %s (is the disk full?).", out);
            return 0;
        }
        fprintf(list, "%s %u %08X\n", l.e[k].name, sz, crc32_of(data, sz));
        free(data);
    }
    iso_close(&iso);
    if (fclose(list) || !u8rename(tmp, path)) { snprintf(err, errlen, "Can't write %s.", path); return 0; }
    return 1;
}

int setup_check(const char *dest, char *err, size_t errlen) {
    char path[1200];
    snprintf(path, sizeof path, "%s/setup.txt", dest);
    FILE *list = u8fopen(path, "r");
    if (!list) { snprintf(err, errlen, "not set up"); return 0; }
    char line[256]; int n = 0;
    while (fgets(line, sizeof line, list)) {
        char name[128]; unsigned size, crc;
        if (line[0] == '#' || sscanf(line, "%127s %u %x", name, &size, &crc) != 3) continue;
        char fp[1400];
        snprintf(fp, sizeof fp, "%s/%s", dest, name);
        FILE *f = u8fopen(fp, "rb");
        long got = -1;
        if (f) { fseek(f, 0, SEEK_END); got = ftell(f); fclose(f); }
        if (got != (long)size) {
            fclose(list);
            snprintf(err, errlen, got < 0 ? "the file %s is missing" : "the file %s has the wrong size", name);
            return 0;
        }
        n++;
    }
    fclose(list);
    if (!n) { snprintf(err, errlen, "setup.txt is empty"); return 0; }
    return 1;
}

/* ---------------------------------------------------------------- dialogs */
static int ask(SDL_MessageBoxFlags kind, const char *msg, const char *b_primary, const char *b_secondary) {
    SDL_MessageBoxButtonData buttons[2];
    int n = 0;
    if (b_secondary) buttons[n++] = (SDL_MessageBoxButtonData){ SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, b_secondary };
    buttons[n++] = (SDL_MessageBoxButtonData){ SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, b_primary };
    SDL_MessageBoxData box = { kind, NULL, TITLE, msg, n, buttons, NULL };
    int hit = 0;
    if (SDL_ShowMessageBox(&box, &hit) != 0) return 0;
    return hit == 1;
}

static int browse_for_iso(char *out, size_t outlen) {
#ifdef _WIN32
    wchar_t file[1024] = L"";
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.lpstrFilter = L"CD image (*.iso)\0*.iso\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof file / sizeof *file;
    ofn.lpstrTitle = L"Select your Hippo Hop disc image (.iso)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, file, -1, out, (int)outlen, NULL, NULL) > 0;
#else
    (void)out; (void)outlen;
    return 0;
#endif
}

static int first_run_setup(const char *assets, const char *reason) {
    char msg[2048];
    if (reason)
        snprintf(msg, sizeof msg,
            "The game files in\n%s\ncan't be used (%s).\n\nSelect your disc image to set them up again.", assets, reason);
    else
        snprintf(msg, sizeof msg,
            "Welcome!\n\n"
            "To play, this game needs your own copy of the original CD:\n"
            "    Timon & Pumbaa's Hippo Hop (Windows, 1996)\n"
            "as a disc image (.iso). It is not included with the game.\n\n"
            "Select the image and the game will copy the files it needs.\n"
            "Your image is only read - it is not changed, moved or deleted.");
    if (!ask(SDL_MESSAGEBOX_INFORMATION, msg, "Browse for the .iso...", "Quit")) return 0;
    for (;;) {
        char iso[1024];
        if (!browse_for_iso(iso, sizeof iso)) {
            if (!ask(SDL_MESSAGEBOX_INFORMATION, "No file selected.\n\nThe game can't start without the disc image.",
                     "Browse again...", "Quit")) return 0;
            continue;
        }
        char err[1024];
        if (setup_from_iso(iso, assets, err, sizeof err)) {
            snprintf(msg, sizeof msg, "Setup complete.\n\nThe game files were copied to:\n%s\n\n"
                     "Your disc image was not changed. You can keep or delete it.", assets);
            ask(SDL_MESSAGEBOX_INFORMATION, msg, "Play", NULL);
            return 1;
        }
        snprintf(msg, sizeof msg, "This file can't be used:\n%s\n\n%s", iso, err);
        if (!ask(SDL_MESSAGEBOX_ERROR, msg, "Browse again...", "Quit")) return 0;
    }
}

int launcher_prepare(const char *base, int argc, char **argv, char *game_dir, size_t len) {
    snprintf(game_dir, len, "%sassets/hippohop", base);
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--setup")) {
            char err[1024];
            if (!setup_from_iso(argv[i + 1], game_dir, err, sizeof err)) {
                fprintf(stderr, "setup failed: %s\n", err);
                ask(SDL_MESSAGEBOX_ERROR, err, "OK", NULL);
                return 0;
            }
            fprintf(stderr, "setup complete: %s\n", game_dir);
        }
    char err[512], probe[1200];
    while (!setup_check(game_dir, err, sizeof err)) {
        snprintf(probe, sizeof probe, "%s/setup.txt", game_dir);
        FILE *f = u8fopen(probe, "r");
        if (f) fclose(f);
        if (!first_run_setup(game_dir, f ? err : NULL)) return 0;
    }
    return 1;
}
