/* First-run setup window (Win32 GDI): welcome -> pick the disc image -> copy with progress ->
 * "All set" -> Play. Drawn by hand: jungle-and-water background, the project's pixel logo,
 * Segoe UI text, rounded buttons with hover states. Scales with the monitor's DPI.
 *
 * Test aids: HIPPO_LAUNCHER_SHOTS=dir renders every screen to PNGs and quits;
 * HIPPO_LAUNCHER_AUTO=disc.iso runs the whole flow without clicks. */
#include "launcher_win.h"
#include "png_write.h"
#include "setup.h"
#include "u8file.h"
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ST_WELCOME, ST_REPAIR, ST_COPYING, ST_DONE, ST_ERROR, ST_COUNT };
enum { BTN_NONE = -1, BTN_PRIMARY = 0, BTN_SECONDARY = 1 };

static struct {
    HWND hwnd;
    int state, dpi, hover, pressed, result, running;
    char assets[1100], reason[600], iso[1100], err[1200], copying[80];
    double progress;
    RECT btn[2]; int nbtn;
    HFONT f_title, f_body, f_small, f_button;
    int font_dpi;
} L;

#define CW 600            /* client size in DIPs */
#define CH 500
#define CB (CH - 92)         /* card bottom */
#define BY0 (CB - 58)        /* buttons */
#define BY1 (CB - 18)
#define TB (CB - 66)         /* text bottom */

static int S(int v) { return MulDiv(v, L.dpi, 96); }
static COLORREF rgb(unsigned v) { return RGB((v >> 16) & 255, (v >> 8) & 255, v & 255); }

static wchar_t *wide(const char *s) {
    static wchar_t buf[4][2048]; static int i;
    wchar_t *w = buf[i++ & 3];
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 2048)) w[0] = 0;
    return w;
}

static void fill(HDC dc, int x0, int y0, int x1, int y1, COLORREF c) {
    RECT r = { x0, y0, x1, y1 };
    HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b);
}
static void vgrad(HDC dc, int x0, int y0, int x1, int y1, unsigned top, unsigned bottom) {
    for (int y = y0; y < y1; y++) {
        int t = y1 - y0 > 1 ? (y - y0) * 256 / (y1 - y0 - 1) : 0;
        unsigned r = (((top >> 16) & 255) * (256 - t) + ((bottom >> 16) & 255) * t) >> 8;
        unsigned g = (((top >> 8) & 255) * (256 - t) + ((bottom >> 8) & 255) * t) >> 8;
        unsigned b = ((top & 255) * (256 - t) + (bottom & 255) * t) >> 8;
        fill(dc, x0, y, x1, y + 1, RGB(r, g, b));
    }
}
static void round_rect(HDC dc, RECT r, int rad, COLORREF fillc, COLORREF edge) {
    HBRUSH b = CreateSolidBrush(fillc);
    HPEN p = CreatePen(PS_SOLID, S(1) > 0 ? S(1) : 1, edge);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
}

/* ---------------------------------------------------------------- pixel logo (as docs/images/logo.svg) */
static const char *glyph(char ch) {
    switch (ch) {
    case 'H': return "10001100011000111111100011000110001";
    case 'I': return "11111001000010000100001000010011111";
    case 'P': return "11110100011000111110100001000010000";
    case 'O': return "01110100011000110001100011000101110";
    case 'R': return "11110100011000111110101001001010001";
    case 'E': return "11111100001000011110100001000011111";
    case 'C': return "01110100011000010000100001000101110";
    case 'M': return "10001110111010110101100011000110001";
    default: return "00000000000000000000000000000000000";
    }
}
static unsigned lerp3(unsigned a, unsigned b, int t) {   /* t 0..256 */
    unsigned r = (((a >> 16) & 255) * (256 - t) + ((b >> 16) & 255) * t) >> 8;
    unsigned g = (((a >> 8) & 255) * (256 - t) + ((b >> 8) & 255) * t) >> 8;
    unsigned bl = ((a & 255) * (256 - t) + (b & 255) * t) >> 8;
    return (r << 16) | (g << 8) | bl;
}
/* one word of pixel letters centred at y (DIPs); colours run top->bottom (vertical) or left->right */
static void pixel_word(HDC dc, const char *text, int y, int cell, const unsigned *stops, int nstops, int horizontal,
                       unsigned outline, int highlight) {
    int n = (int)strlen(text), cols = n * 5 + (n - 1);
    int x0 = (CW - cols * cell) / 2;
    int pad = cell / 5 > 1 ? cell / 5 : 1;
    for (int pass = 0; pass < 4; pass++) {
        for (int i = 0; i < n; i++) {
            const char *g = glyph(text[i]);
            for (int r = 0; r < 7; r++) for (int c = 0; c < 5; c++) {
                if (g[r * 5 + c] != '1') continue;
                int x = x0 + (i * 6 + c) * cell, yy = y + r * cell;
                if (pass == 0) fill(dc, S(x + pad), S(yy + pad), S(x + cell + 2 * pad), S(yy + cell + 2 * pad), rgb(outline));
                else if (pass == 1) fill(dc, S(x - pad), S(yy - pad), S(x + cell + pad), S(yy + cell + pad), rgb(outline));
                else if (pass == 2) {
                    int t = horizontal ? (i * 6 + c) * 256 / (cols > 1 ? cols - 1 : 1) : r * 256 / 6;
                    int seg = t * (nstops - 1) / 257, lt = (t * (nstops - 1)) % 257;
                    if (seg >= nstops - 1) { seg = nstops - 2; lt = 256; }
                    fill(dc, S(x), S(yy), S(x + cell), S(yy + cell), rgb(lerp3(stops[seg], stops[seg + 1], lt)));
                } else if (highlight && (r == 0 || g[(r - 1) * 5 + c] != '1')) {
                    int t = r * 256 / 6;
                    int seg = t * (nstops - 1) / 257, lt = (t * (nstops - 1)) % 257;
                    if (seg >= nstops - 1) { seg = nstops - 2; lt = 256; }
                    unsigned base = lerp3(stops[seg], stops[seg + 1], lt);
                    fill(dc, S(x), S(yy), S(x + cell), S(yy) + (S(cell) / 4 > 1 ? S(cell) / 4 : 1), rgb(lerp3(base, 0xFFFFFF, 140)));
                }
            }
        }
    }
}
static void leaf(HDC dc, int x, int y, int s, int flip) {
    static const char *pat[6] = { "00110", "01111", "11111", "11110", "01100", "10000" };
    for (int r = 0; r < 6; r++) for (int c = 0; c < 5; c++)
        if (pat[r][c] == '1') { int cc = flip ? 4 - c : c; fill(dc, S(x + cc * s), S(y + r * s), S(x + cc * s + s), S(y + r * s + s), rgb(0x3FAE4A)); }
}

/* ---------------------------------------------------------------- fonts */
static void make_fonts(void) {
    if (L.f_title && L.font_dpi == L.dpi) return;
    if (L.f_title) { DeleteObject(L.f_title); DeleteObject(L.f_body); DeleteObject(L.f_small); DeleteObject(L.f_button); }
    L.f_title = CreateFontW(-S(22), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    L.f_body = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    L.f_small = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    L.f_button = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    L.font_dpi = L.dpi;
}

/* ---------------------------------------------------------------- screens */
static const char *base_name(const char *p) {
    const char *b = p;
    for (const char *s = p; *s; s++) if (*s == '/' || *s == '\\') b = s + 1;
    return b;
}

static void text_in(HDC dc, HFONT f, COLORREF c, const char *s, int x0, int y0, int x1, int y1, UINT fmt) {
    RECT r = { S(x0), S(y0), S(x1), S(y1) };
    SelectObject(dc, f); SetTextColor(dc, c);
    DrawTextW(dc, wide(s), -1, &r, fmt | DT_NOPREFIX);
}

static void button(HDC dc, int i, const char *label, int x0, int y0, int x1, int y1, int primary) {
    RECT r = { S(x0), S(y0), S(x1), S(y1) };
    L.btn[i] = r;
    if (i + 1 > L.nbtn) L.nbtn = i + 1;
    int hot = L.hover == i, down = L.pressed == i && hot;
    if (primary) {
        unsigned top = hot ? 0xE8FF8A : 0xD9FF6E, bottom = hot ? 0x5BD46C : 0x46C35A;
        if (down) { top = 0x46C35A; bottom = 0x3A9E4A; }
        HRGN rgn = CreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, S(12), S(12));
        SelectClipRgn(dc, rgn);
        vgrad(dc, r.left, r.top, r.right, r.bottom, top, bottom);
        SelectClipRgn(dc, NULL); DeleteObject(rgn);
        HBRUSH b = CreateSolidBrush(rgb(0x10301A));
        HRGN edge = CreateRoundRectRgn(r.left, r.top, r.right + 1, r.bottom + 1, S(12), S(12));
        FrameRgn(dc, edge, b, 1, 1); DeleteObject(edge); DeleteObject(b);
        text_in(dc, L.f_button, rgb(0x10301A), label, x0, y0, x1, y1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        round_rect(dc, r, S(12), rgb(hot ? 0x1E4A4C : 0x143A3C), rgb(hot ? 0x7FD3C8 : 0x3F7F78));
        text_in(dc, L.f_button, rgb(hot ? 0xFFFFFF : 0xD7EFEA), label, x0, y0, x1, y1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

static void paint(HDC dc) {
    make_fonts();
    L.nbtn = 0;
    /* background: jungle at the top, water at the bottom */
    vgrad(dc, 0, 0, S(CW), S(CH - 70), 0x0F4A40, 0x082A2C);
    vgrad(dc, 0, S(CH - 70), S(CW), S(CH), 0x1C6FC4, 0x0B3F7A);
    for (int k = 0; k < 6; k++) {
        int x = (k * 113 + 37) % (CW - 80), y = CH - 62 + (k % 2) * 12, w = 40 + (k * 17) % 50;
        fill(dc, S(x), S(y), S(x + w), S(y + 3), rgb(0x3EC4F0));
        fill(dc, S(x + 8), S(y + 6), S(x + w - 8), S(y + 9), rgb(0x2A9BD8));
    }
    SetBkMode(dc, TRANSPARENT);

    /* logo */
    static const unsigned water[3] = { 0xB8F6FF, 0x3EC4F0, 0x1C6FC4 };
    static const unsigned jungle[2] = { 0xD9FF6E, 0x46C35A };
    pixel_word(dc, "HIPPO HOP", 26, 7, water, 3, 0, 0x0B2233, 1);
    pixel_word(dc, "RECOMP", 26 + 7 * 7 + 16, 5, jungle, 2, 1, 0x10301A, 0);
    leaf(dc, 40, 42, 5, 0); leaf(dc, CW - 66, 34, 5, 1);

    /* card */
    RECT card = { S(36), S(150), S(CW - 36), S(CB) };
    round_rect(dc, card, S(18), rgb(0x0A2427), rgb(0x24605A));
    int tx0 = 60, tx1 = CW - 60;
    char body[3000];
    switch (L.state) {
    case ST_WELCOME:
        text_in(dc, L.f_title, rgb(0xFFFFFF), "Welcome to Hippo Hop!", tx0, 166, tx1, 200, DT_LEFT | DT_SINGLELINE);
        text_in(dc, L.f_body, rgb(0xCFE7E2),
                "To play, you need your own copy of the original Windows CD, Disney's Hot Shots: Hippo Hop (1996), "
                "as a disc image (.iso). It isn't included with the game.\n\n"
                "Choose your image and the game copies what it needs. Your image is only read, never changed.",
                tx0, 206, tx1, TB, DT_LEFT | DT_WORDBREAK);
        button(dc, BTN_PRIMARY, "Choose disc image\xE2\x80\xA6", CW - 60 - 210 - 12 - 110, BY0, CW - 60 - 12 - 110, BY1, 1);
        button(dc, BTN_SECONDARY, "Quit", CW - 60 - 110, BY0, CW - 60, BY1, 0);
        break;
    case ST_REPAIR:
        text_in(dc, L.f_title, rgb(0xFFFFFF), "The game files need setting up again", tx0, 166, tx1, 200, DT_LEFT | DT_SINGLELINE);
        snprintf(body, sizeof body, "The files in the assets folder can't be used (%s).\n\nChoose your disc image and the game will copy them again.", L.reason);
        text_in(dc, L.f_body, rgb(0xCFE7E2), body, tx0, 206, tx1, TB, DT_LEFT | DT_WORDBREAK);
        button(dc, BTN_PRIMARY, "Choose disc image\xE2\x80\xA6", CW - 60 - 210 - 12 - 110, BY0, CW - 60 - 12 - 110, BY1, 1);
        button(dc, BTN_SECONDARY, "Quit", CW - 60 - 110, BY0, CW - 60, BY1, 0);
        break;
    case ST_COPYING: {
        text_in(dc, L.f_title, rgb(0xFFFFFF), "Setting up\xE2\x80\xA6", tx0, 166, tx1, 200, DT_LEFT | DT_SINGLELINE);
        snprintf(body, sizeof body, "Copying the game files from %s", base_name(L.iso));
        text_in(dc, L.f_body, rgb(0xCFE7E2), body, tx0, 206, tx1, 232, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT bar = { S(tx0), S(250), S(tx1), S(270) };
        round_rect(dc, bar, S(10), rgb(0x143A3C), rgb(0x3F7F78));
        int w = (int)((S(tx1) - S(tx0) - 4) * (L.progress < 0 ? 0 : L.progress > 1 ? 1 : L.progress));
        if (w > S(6)) {
            HRGN rgn = CreateRoundRectRgn(bar.left + 2, bar.top + 2, bar.left + 2 + w + 1, bar.bottom - 1, S(8), S(8));
            SelectClipRgn(dc, rgn);
            vgrad(dc, bar.left + 2, bar.top + 2, bar.left + 2 + w, bar.bottom - 2, 0xD9FF6E, 0x46C35A);
            SelectClipRgn(dc, NULL); DeleteObject(rgn);
        }
        snprintf(body, sizeof body, "%d%%   %s", (int)(L.progress * 100 + 0.5), L.copying);
        text_in(dc, L.f_small, rgb(0x9CC9C2), body, tx0, 278, tx1, 300, DT_LEFT | DT_SINGLELINE);
        break;
    }
    case ST_DONE:
        text_in(dc, L.f_title, rgb(0xFFFFFF), "All set!", tx0, 166, tx1, 200, DT_LEFT | DT_SINGLELINE);
        snprintf(body, sizeof body, "The game files were copied to the assets folder next to the game. Your disc image wasn't "
                                    "changed: you can keep it or delete it.\n\nHave fun hopping!");
        text_in(dc, L.f_body, rgb(0xCFE7E2), body, tx0, 206, tx1, TB, DT_LEFT | DT_WORDBREAK);
        button(dc, BTN_PRIMARY, "Play", CW - 60 - 160, BY0, CW - 60, BY1, 1);
        break;
    case ST_ERROR:
        text_in(dc, L.f_title, rgb(0xFFD27A), "That file can't be used", tx0, 166, tx1, 200, DT_LEFT | DT_SINGLELINE);
        text_in(dc, L.f_small, rgb(0x9CC9C2), base_name(L.iso), tx0, 204, tx1, 222, DT_LEFT | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        snprintf(body, sizeof body, "%s\n\nThe game needs the Windows CD of Disney's Hot Shots: Hippo Hop.", L.err);
        text_in(dc, L.f_body, rgb(0xCFE7E2), body, tx0, 228, tx1, TB, DT_LEFT | DT_WORDBREAK);
        button(dc, BTN_PRIMARY, "Choose another file\xE2\x80\xA6", CW - 60 - 210 - 12 - 110, BY0, CW - 60 - 12 - 110, BY1, 1);
        button(dc, BTN_SECONDARY, "Quit", CW - 60 - 110, BY0, CW - 60, BY1, 0);
        break;
    }
    text_in(dc, L.f_small, rgb(0xBFE9FF), "HippoHop-Recomp  \xC2\xB7  unofficial fan project, no game files included",
            0, CH - 28, CW, CH - 8, DT_CENTER | DT_SINGLELINE);
}

/* ---------------------------------------------------------------- window */
static void redraw(void) { if (L.hwnd) { InvalidateRect(L.hwnd, NULL, FALSE); UpdateWindow(L.hwnd); } }

static void pump_messages(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_LBUTTONDOWN || m.message == WM_KEYDOWN) continue;   /* busy: ignore input */
        TranslateMessage(&m); DispatchMessageW(&m);
    }
}
static void on_progress(unsigned long long done, unsigned long long total, const char *name) {
    L.progress = total ? (double)done / (double)total : 1.0;
    snprintf(L.copying, sizeof L.copying, "%s", name);
    redraw();
    pump_messages();
}

static int browse(char *out, size_t outlen) {
    wchar_t file[1024] = L"";
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = L.hwnd;
    ofn.lpstrFilter = L"CD image (*.iso)\0*.iso\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof file / sizeof *file;
    ofn.lpstrTitle = L"Choose your Hippo Hop disc image (.iso)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, file, -1, out, (int)outlen, NULL, NULL) > 0;
}

static void choose_and_copy(void) {
    const char *auto_iso = getenv("HIPPO_LAUNCHER_AUTO");
    if (auto_iso) snprintf(L.iso, sizeof L.iso, "%s", auto_iso);
    else if (!browse(L.iso, sizeof L.iso)) return;
    L.state = ST_COPYING; L.progress = 0; L.copying[0] = 0; L.hover = BTN_NONE;
    redraw();
    setup_progress = on_progress;
    int ok = setup_from_iso(L.iso, L.assets, L.err, sizeof L.err);
    setup_progress = NULL;
    L.state = ok ? ST_DONE : ST_ERROR;
    redraw();
    if (getenv("HIPPO_LAUNCHER_AUTO") && ok) SetTimer(L.hwnd, 2, 1500, NULL);
}

static void activate(int b) {
    if (b == BTN_NONE) return;
    switch (L.state) {
    case ST_WELCOME: case ST_REPAIR: case ST_ERROR:
        if (b == BTN_PRIMARY) choose_and_copy();
        else { L.result = 0; L.running = 0; }
        break;
    case ST_DONE:
        if (b == BTN_PRIMARY) { L.result = 1; L.running = 0; }
        break;
    }
}

static int hit(int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < L.nbtn; i++) if (PtInRect(&L.btn[i], p)) return i;
    return BTN_NONE;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(mem, bm);
        paint(mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bm); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:   /* HIPPO_LAUNCHER_AUTO=disc.iso (testing): press the primary button by itself */
        KillTimer(h, wp);
        activate(BTN_PRIMARY);
        return 0;
    case WM_MOUSEMOVE: {
        int b = hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (b != L.hover) { L.hover = b; redraw(); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 }; TrackMouseEvent(&t);
        SetCursor(LoadCursor(NULL, b != BTN_NONE ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) return TRUE; break;
    case WM_MOUSELEAVE: if (L.hover != BTN_NONE) { L.hover = BTN_NONE; redraw(); } return 0;
    case WM_LBUTTONDOWN: L.pressed = hit((short)LOWORD(lp), (short)HIWORD(lp)); SetCapture(h); redraw(); return 0;
    case WM_LBUTTONUP: {
        int b = hit((short)LOWORD(lp), (short)HIWORD(lp)), was = L.pressed;
        L.pressed = BTN_NONE; ReleaseCapture(); redraw();
        if (b != BTN_NONE && b == was) activate(b);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_RETURN) activate(BTN_PRIMARY);
        else if (wp == VK_ESCAPE && L.state != ST_COPYING) { L.result = 0; L.running = 0; }
        return 0;
    case WM_DPICHANGED: {
        L.dpi = HIWORD(wp);
        RECT *r = (RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        redraw();
        return 0;
    }
    case WM_CLOSE:
        if (L.state != ST_COPYING) { L.result = L.state == ST_DONE; L.running = 0; }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* render every screen to PNGs (testing) */
static void shots(const char *dir) {
    u8mkdir(dir);
    L.dpi = 96 * 3 / 2;
    HDC screen = GetDC(NULL);
    int w = S(CW), hgt = S(CH);
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -hgt;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits;
    HBITMAP bm = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HDC mem = CreateCompatibleDC(screen);
    SelectObject(mem, bm);
    static const char *names[ST_COUNT] = { "welcome", "repair", "copying", "done", "error" };
    snprintf(L.iso, sizeof L.iso, "C:/Games/HIPPO_HOP.iso");
    snprintf(L.reason, sizeof L.reason, "the file JUNGHIPP.BIN is missing");
    snprintf(L.err, sizeof L.err, "The image has no HIPPOHOP folder, so it is not the Hippo Hop disc.");
    snprintf(L.copying, sizeof L.copying, "JUNGHIPP.BIN");
    L.progress = 0.62;
    for (int s = 0; s < ST_COUNT; s++) {
        L.state = s; L.hover = s == ST_DONE ? BTN_PRIMARY : BTN_NONE;
        paint(mem); GdiFlush();
        uint32_t *px = bits;
        for (int i = 0; i < w * hgt; i++) px[i] |= 0xFF000000u;
        char path[1200]; snprintf(path, sizeof path, "%s/launcher_%s.png", dir, names[s]);
        png_write_argb(path, px, w, hgt, 1);
    }
    DeleteDC(mem); DeleteObject(bm); ReleaseDC(NULL, screen);
}

int launcher_window(const char *assets, const char *reason) {
    memset(&L, 0, sizeof L);
    snprintf(L.assets, sizeof L.assets, "%s", assets);
    if (reason) snprintf(L.reason, sizeof L.reason, "%s", reason);
    L.state = reason ? ST_REPAIR : ST_WELCOME;
    L.hover = L.pressed = BTN_NONE;
    if (getenv("HIPPO_LAUNCHER_SHOTS")) { shots(getenv("HIPPO_LAUNCHER_SHOTS")); return 0; }

    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW wc; memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = L"HippoHopSetup";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(inst, MAKEINTRESOURCE(1));
    RegisterClassW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    /* size for the DPI of the monitor the window will open on */
    POINT pt = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    UINT dx = 96, dy = 96;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    typedef HRESULT (WINAPI *GetDpiForMonitor_t)(HMONITOR, int, UINT *, UINT *);
    GetDpiForMonitor_t gdfm = shcore ? (GetDpiForMonitor_t)(void *)GetProcAddress(shcore, "GetDpiForMonitor") : NULL;
    if (!gdfm || gdfm(mon, 0, &dx, &dy) != S_OK) dx = 96;
    L.dpi = (int)dx;
    RECT r = { 0, 0, S(CW), S(CH) };
    AdjustWindowRect(&r, style, FALSE);
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(mon, &mi);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2, y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2;
    L.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Hippo Hop Setup", style, x, y, ww, wh, NULL, NULL, inst, NULL);
    if (!L.hwnd) return 0;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(L.hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    ShowWindow(L.hwnd, SW_SHOW);
    SetForegroundWindow(L.hwnd);
    L.running = 1;
    if (getenv("HIPPO_LAUNCHER_AUTO")) SetTimer(L.hwnd, 1, 1500, NULL);
    MSG m;
    while (L.running && GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    DestroyWindow(L.hwnd);
    L.hwnd = NULL;
    pump_messages();
    return L.result;
}
