/* Host (Win32) helpers, kept apart so the API files can use the Win16 function names. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

void host_full_path(const char *in, char *out, size_t n) {
    if (!GetFullPathNameA(in, (DWORD)n, out, NULL)) snprintf(out, n, "%s", in);
}
unsigned host_ini_int(const char *app, const char *key, int def, const char *file) {
    return GetPrivateProfileIntA(app, key, def, file);
}
unsigned host_ini_str(const char *app, const char *key, const char *def, char *buf, unsigned n, const char *file) {
    return GetPrivateProfileStringA(app, key, def, buf, n, file);
}
int host_ini_write(const char *app, const char *key, const char *val, const char *file) {
    return WritePrivateProfileStringA(app, key, val, file);
}
/* deterministic tests: every clock the game can read comes from this (NULL = real time) */
unsigned (*host_virtual_clock)(void);
unsigned host_ticks(void) { return host_virtual_clock ? host_virtual_clock() : GetTickCount(); }

/* character for a key press in the player's keyboard layout; keystate is Windows-style
 * (0x80 = down, 1 = toggled). Returns 0 when the key makes no character. */
int host_key_char(int vk, int scancode, const unsigned char *keystate) {
    BYTE ks[256];
    memcpy(ks, keystate, 256);
    ks[VK_SHIFT] |= ks[0x10] & 0x80; ks[VK_CONTROL] |= ks[0x11] & 0x80;
    if (ks[0x10] & 0x80) ks[VK_LSHIFT] |= 0x80;
    if (ks[0x11] & 0x80) ks[VK_LCONTROL] |= 0x80;
    WORD out[2] = { 0, 0 };
    UINT sc = scancode ? (UINT)scancode : MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
    int n = ToAscii((UINT)vk, sc, ks, out, 0);
    return n == 1 ? (out[0] & 0xFF) : 0;
}

/* ---------------------------------------------------------------- native MIDI (winmm) */
#include <mmsystem.h>
static HMIDIOUT host_midi;
int host_midi_open(void) {
    if (host_midi) return 0;
    if (getenv("HIPPO_NOMIDI")) return -1;
    return midiOutOpen(&host_midi, MIDI_MAPPER, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR ? 0 : -1;
}
void host_midi_short(unsigned msg) { if (host_midi) midiOutShortMsg(host_midi, msg); }
void host_midi_reset(void) { if (host_midi) midiOutReset(host_midi); }
void host_midi_close(void) { if (host_midi) { midiOutReset(host_midi); midiOutClose(host_midi); host_midi = 0; } }
unsigned host_time_ms(void) { return host_virtual_clock ? host_virtual_clock() : timeGetTime(); }

/* ---------------------------------------------------------------- text (Win32 GDI renders, we blit) */
static HFONT make_font(const unsigned char *lf) {
    if (!lf) return (HFONT)GetStockObject(SYSTEM_FONT);
    short h, w, esc, ori, wt;
    memcpy(&h, lf, 2); memcpy(&w, lf + 2, 2); memcpy(&esc, lf + 4, 2); memcpy(&ori, lf + 6, 2); memcpy(&wt, lf + 8, 2);
    char face[33]; memcpy(face, lf + 18, 32); face[32] = 0;
    if (!face[0] && !h) return (HFONT)GetStockObject(SYSTEM_FONT);
    return CreateFontA(h, w, esc, ori, wt, lf[10], lf[11], lf[12], lf[13], lf[14], lf[15], NONANTIALIASED_QUALITY, lf[17], face);
}

void host_add_font(const char *path) { AddFontResourceExA(path, FR_PRIVATE, 0); }

/* Draws (or measures, DT_CALCRECT) text. rect: left, top, right, bottom in/out (relative).
 * Returns the text height; *mask gets a malloc'd w*h coverage map (1 = ink) when drawing. */
int host_text(const unsigned char *lf, const char *text, int len, unsigned fmt, int rect[4], unsigned char **mask) {
    HDC dc = CreateCompatibleDC(NULL);
    HFONT f = make_font(lf), of = (HFONT)SelectObject(dc, f);
    RECT r = { 0, 0, rect[2] - rect[0], rect[3] - rect[1] };
    int h;
    if (fmt & DT_CALCRECT) {
        h = DrawTextA(dc, text, len, &r, fmt);
        rect[2] = rect[0] + r.right; rect[3] = rect[1] + r.bottom;
        if (mask) *mask = NULL;
    } else {
        int w = r.right > 0 ? r.right : 1, hh = r.bottom > 0 ? r.bottom : 1;
        BITMAPINFO bi; memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -hh;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        void *bits = NULL;
        HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        HBITMAP ob = (HBITMAP)SelectObject(dc, bm);
        memset(bits, 0, (size_t)w * hh * 4);
        SetTextColor(dc, RGB(255, 255, 255)); SetBkMode(dc, TRANSPARENT);
        h = DrawTextA(dc, text, len, &r, fmt);
        GdiFlush();
        if (mask) {
            *mask = malloc((size_t)w * hh);
            const unsigned *px = bits;
            for (int i = 0; i < w * hh; i++) (*mask)[i] = (px[i] & 0xFF) > 127;
        }
        SelectObject(dc, ob); DeleteObject(bm);
    }
    SelectObject(dc, of);
    if (lf) DeleteObject(f);
    DeleteDC(dc);
    return h;
}
