/* USER: window classes, windows, the message queue, painting, input, resources and strings.
 *
 * The desktop is the 640x480 screen. Windows have no frames (client = window rectangle): the
 * game runs in one 640x480 window, and the host shows that surface.
 */
#include "gdi.h"
#include "win16.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define C (a->c)

unsigned host_time_ms(void);
int host_key_char(int vk, int scancode, const unsigned char *keystate);
int host_text(const unsigned char *lf, const char *text, int len, unsigned fmt, int rect[4], unsigned char **mask);
void host_add_font(const char *path);

UserHost user_host;

/* ---------------------------------------------------------------- classes */
typedef struct {
    int used; char name[64]; uint16_t style; uint32_t proc; uint16_t cls_extra, wnd_extra, hinst, icon, cursor, brush;
    uint32_t menu; uint8_t extra[64]; uint16_t atom;
} Class16;
static Class16 classes[32];

static Class16 *find_class(const char *name) {
    for (int i = 0; i < 32; i++) if (classes[i].used && !_stricmp(classes[i].name, name)) return &classes[i];
    return NULL;
}

/* ---------------------------------------------------------------- windows */
#define MAXWND 64
#define HWND_BASE 0x3000
#define HWND_DESKTOP_ 0x2FFE
typedef struct {
    int used; Class16 *cls; uint32_t proc, style, exstyle;
    int x, y, w, h; uint16_t parent, hinst, id;
    char text[128]; uint8_t extra[128];
    int visible;
    int upd; Rect16 upd_r; int upd_erase;
    uint16_t own_dc;                     /* CS_OWNDC/CS_CLASSDC: one DC kept for the window's life */
    Rect16 paint_clip; int paint_has_clip;   /* own DC's clip saved by BeginPaint */
} Wnd16;
static Wnd16 wnds[MAXWND];
static uint16_t focus_wnd, capture_wnd, active_wnd;

static Wnd16 *wnd(uint16_t h) {
    unsigned i = (unsigned)(h - HWND_BASE) / 2;
    if (h < HWND_BASE || i >= MAXWND || !wnds[i].used) return NULL;
    return &wnds[i];
}
static uint16_t hwnd_of(Wnd16 *w) { return (uint16_t)(HWND_BASE + 2 * (w - wnds)); }

int user_window_origin(uint16_t hwnd, int *x, int *y, int *w, int *h) {
    Wnd16 *p = wnd(hwnd);
    if (!p) { *x = 0; *y = 0; *w = SCREEN_W; *h = SCREEN_H; return 0; }
    int ax = p->x, ay = p->y;
    for (Wnd16 *q = wnd(p->parent); q; q = wnd(q->parent)) { ax += q->x; ay += q->y; }
    *x = ax; *y = ay; *w = p->w; *h = p->h;
    return 1;
}

/* ---------------------------------------------------------------- message queue */
typedef struct { uint16_t hwnd, msg, wp; uint32_t lp, time; int16_t x, y; } Msg16;
static Msg16 queue[256];
static int qhead, qtail;
static int quit_posted; static uint16_t quit_code;
static uint16_t cur_cursor;      /* defined with the cursor code below */
static int mouse_x, mouse_y, mouse_buttons;
static uint8_t keystate[256];
static int cursor_count;
static uint32_t last_present;

void win16_post_message(uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp) {
    int n = (qtail + 1) & 255;
    if (n == qhead) return;
    queue[qtail] = (Msg16){ hwnd, msg, wp, lp, host_time_ms(), (int16_t)mouse_x, (int16_t)mouse_y };
    qtail = n;
}

static uint32_t send(uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp);

static uint32_t def_window_proc(uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp);

static uint32_t call_proc(uint32_t proc, uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp) {
    uint16_t dsel; NEMod *um = win16_system_module("USER");
    dsel = um->thunk_sel;
    if ((proc >> 16) == dsel) {             /* the class uses USER's DefWindowProc directly */
        return def_window_proc(hwnd, msg, wp, lp);
    }
    uint16_t args[5] = { hwnd, msg, wp, (uint16_t)(lp >> 16), (uint16_t)lp };
    return win16_callback(proc, args, 5);
}

static uint32_t send(uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp) {
    Wnd16 *w = wnd(hwnd);
    if (!w) return 0;
    return call_proc(w->proc, hwnd, msg, wp, lp);
}

void user_broadcast(uint16_t msg, uint16_t wp, uint32_t lp) {
    for (int i = 0; i < MAXWND; i++) if (wnds[i].used && !wnds[i].parent) send(hwnd_of(&wnds[i]), msg, wp, lp);
}

/* screen -> window under the point (top-most visible top-level window) */
static Wnd16 *window_at(int x, int y) {
    for (int i = MAXWND - 1; i >= 0; i--) {
        Wnd16 *w = &wnds[i];
        if (!w->used || !w->visible || w->parent) continue;
        if (x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) return w;
    }
    return NULL;
}

void user_input_mouse(int x, int y, int down, int up) {
    uint16_t target = capture_wnd;
    if (!target) { Wnd16 *w = window_at(x, y); target = w ? hwnd_of(w) : 0; }
    if (!target) target = active_wnd;
    int moved = x != mouse_x || y != mouse_y;
    mouse_x = x; mouse_y = y;
    Wnd16 *w = wnd(target);
    if (!w) { mouse_buttons = (mouse_buttons | down) & ~up; return; }
    int ox, oy, ww, hh; user_window_origin(target, &ox, &oy, &ww, &hh);
    uint32_t lp = ((uint32_t)(uint16_t)(y - oy) << 16) | (uint16_t)(x - ox);
    /* WM_SETCURSOR (HTCLIENT, mouse message) before the mouse message, as Windows sends it;
     * this runs inside PeekMessage, where Windows also sends it */
    if (moved || down || up) {
        uint16_t mm = down & 1 ? 0x201 : down & 2 ? 0x204 : up & 1 ? 0x202 : up & 2 ? 0x205 : 0x200;
        send(target, 0x20, target, ((uint32_t)mm << 16) | 1);
    }
    if (moved) win16_post_message(target, 0x200, (uint16_t)(mouse_buttons | (keystate[0x10] & 0x80 ? 4 : 0) | (keystate[0x11] & 0x80 ? 8 : 0)), lp);
    for (int b = 0; b < 2; b++) {
        int bit = 1 << b;
        if (down & bit) { mouse_buttons |= bit; win16_post_message(target, b ? 0x204 : 0x201, (uint16_t)mouse_buttons, lp); }
        if (up & bit) { mouse_buttons &= ~bit; win16_post_message(target, b ? 0x205 : 0x202, (uint16_t)mouse_buttons, lp); }
    }
}

void user_input_key(int vk, int down, int scancode) {
    vk &= 255;
    if (down) { if (!(keystate[vk] & 0x80)) keystate[vk] ^= 1; keystate[vk] |= 0x80; }
    else keystate[vk] &= 0x7F;
    uint16_t target = focus_wnd ? focus_wnd : active_wnd;
    if (!target) return;
    uint32_t lp = 1 | ((uint32_t)(scancode & 0xFF) << 16) | (down ? 0 : 0xC0000000u);
    int sys = (keystate[0x12] & 0x80) && vk != 0x12;
    win16_post_message(target, (uint16_t)((down ? 0x100 : 0x101) + (sys ? 4 : 0)), (uint16_t)vk, lp);
}
void user_input_char(int ch) {
    uint16_t target = focus_wnd ? focus_wnd : active_wnd;
    if (W.trace_api) fprintf(stderr, "[user] WM_CHAR %02X '%c'\n", ch, ch >= 0x20 && ch < 0x7F ? ch : '?');
    if (target) win16_post_message(target, 0x102, (uint16_t)ch, 1);
}

int user_quit_posted(void) { return quit_posted; }
void user_request_close(void) {
    uint16_t target = active_wnd;
    if (!target) for (int i = 0; i < MAXWND; i++) if (wnds[i].used && !wnds[i].parent) { target = hwnd_of(&wnds[i]); break; }
    if (target) win16_post_message(target, 0x10, 0, 0);   /* WM_CLOSE, as the window's close box would */
}

void user_present_if_due(void) {
    uint32_t now = host_time_ms();
    if ((g_screen_dirty || g_palette_dirty) && now - last_present >= 15) {
        last_present = now;
        if (user_host.present) user_host.present();
        g_screen_dirty = 0; g_palette_dirty = 0;
        g_frames++;
    }
}

/* ---------------------------------------------------------------- painting */
static void invalidate(Wnd16 *w, const Rect16 *r, int erase) {
    Rect16 full = { 0, 0, (int16_t)w->w, (int16_t)w->h };
    if (!r) r = &full;
    if (!w->upd) { w->upd_r = *r; w->upd = 1; }
    else {
        if (r->left < w->upd_r.left) w->upd_r.left = r->left;
        if (r->top < w->upd_r.top) w->upd_r.top = r->top;
        if (r->right > w->upd_r.right) w->upd_r.right = r->right;
        if (r->bottom > w->upd_r.bottom) w->upd_r.bottom = r->bottom;
    }
    if (erase) w->upd_erase = 1;
}

static void InvalidateRect(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); uint8_t *r = arg_p(a); uint16_t erase = arg_w(a);
    if (w) invalidate(w, (Rect16 *)r, erase);
    ret_w(a, 1);
}
static void ValidateRect(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); arg_p(a);
    if (w) { w->upd = 0; w->upd_erase = 0; }
    ret_w(a, 1);
}
static void UpdateWindow(ApiCall *a) {
    uint16_t h = arg_w(a);
    Wnd16 *w = wnd(h);
    if (w && w->upd && w->visible) send(h, 0x0F, 0, 0);
    ret_w(a, 1);
}
static void BeginPaint(ApiCall *a) {
    uint16_t h = arg_w(a); uint8_t *ps = arg_p(a);
    Wnd16 *w = wnd(h);
    uint16_t hdc = w && w->own_dc ? w->own_dc : gdi_create_dc(h, 0);
    DC16 *d = gdi_dc(hdc);
    Rect16 r = { 0, 0, 0, 0 };
    int erase = 0;
    if (w && w->own_dc) { w->paint_clip = d->clip; w->paint_has_clip = d->has_clip; }
    if (w) {
        r = w->upd ? w->upd_r : (Rect16){ 0, 0, (int16_t)w->w, (int16_t)w->h };
        erase = w->upd_erase;
        int ox, oy, ww, hh; user_window_origin(h, &ox, &oy, &ww, &hh);
        d->clip = (Rect16){ (int16_t)(r.left + ox), (int16_t)(r.top + oy), (int16_t)(r.right + ox), (int16_t)(r.bottom + oy) };
        d->has_clip = 1;
        w->upd = 0; w->upd_erase = 0;
        if (erase && !send(h, 0x14, hdc, 0)) erase = 1; else erase = 0;
    }
    if (ps) {
        memset(ps, 0, 32);
        ps[0] = (uint8_t)hdc; ps[1] = (uint8_t)(hdc >> 8);
        ps[2] = (uint8_t)erase;
        memcpy(ps + 4, &r, 8);
    }
    ret_w(a, hdc);
}
static void EndPaint(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); uint8_t *ps = arg_p(a);
    if (ps) {
        uint16_t hdc = (uint16_t)(ps[0] | (ps[1] << 8));
        DC16 *d = gdi_dc(hdc);
        if (w && w->own_dc == hdc) { if (d) { d->clip = w->paint_clip; d->has_clip = w->paint_has_clip; } }
        else gdi_free_dc(hdc);
    }
    ret_w(a, 1);
}
static void GetDC(ApiCall *a) {
    uint16_t h = arg_w(a); Wnd16 *w = wnd(h);
    ret_w(a, w && w->own_dc ? w->own_dc : gdi_create_dc(w ? h : 0, 0));
}
static void ReleaseDC(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); uint16_t hdc = arg_w(a);
    if (!w || w->own_dc != hdc) gdi_free_dc(hdc);     /* a window's own DC is never released */
    ret_w(a, 1);
}

static uint8_t brush_index(DC16 *d, uint16_t hbr) {
    static const uint32_t syscolors[] = { 0xC0C0C0, 0x808000, 0x800000, 0x808080, 0xC0C0C0, 0xFFFFFF, 0x000000,
                                          0x000000, 0x000000, 0xFFFFFF, 0xC0C0C0, 0xC0C0C0, 0x808080, 0x800000, 0xFFFFFF,
                                          0xC0C0C0, 0x808080, 0x808080, 0x000000, 0xC0C0C0, 0xFFFFFF };
    if (hbr && hbr <= 21) {
        uint32_t rgb = syscolors[hbr - 1];
        return gdi_color_index(d, ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF));
    }
    GdiObj *b = gdi_obj(hbr, OBJ_BRUSH);
    return b ? gdi_color_index(d, b->u.brush.color) : 0;
}
static void FillRect(ApiCall *a) {
    uint16_t hdc = arg_w(a); uint8_t *rp = arg_p(a); uint16_t hbr = arg_w(a);
    DC16 *d = gdi_dc(hdc);
    if (d && rp) {
        Rect16 r; memcpy(&r, rp, 8);
        GdiObj *b = gdi_obj(hbr, OBJ_BRUSH);
        if (!b || b->u.brush.style != 1) gdi_fill_rect(d, r.left, r.top, r.right, r.bottom, brush_index(d, hbr));
    }
    ret_w(a, 1);
}

static void ScrollDC(ApiCall *a) {
    uint16_t hdc = arg_w(a); int16_t dx = arg_sw(a), dy = arg_sw(a); uint8_t *rs = arg_p(a), *rc = arg_p(a);
    arg_w(a); uint8_t *ru = arg_p(a);
    (void)rc;
    DC16 *d = gdi_dc(hdc);
    Surface *s = d ? gdi_dc_surface(d) : NULL;
    if (!s || !rs) { ret_w(a, 0); return; }
    Rect16 r; memcpy(&r, rs, 8);
    int ox = 0, oy = 0, ww, hh;
    if (!d->memory && d->hwnd) user_window_origin(d->hwnd, &ox, &oy, &ww, &hh);
    int w = r.right - r.left, h = r.bottom - r.top;
    uint8_t *tmp = malloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1));
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int sx = r.left + ox + x, sy = r.top + oy + y;
        tmp[y * w + x] = (sx >= 0 && sy >= 0 && sx < s->w && sy < s->h) ? s->px[sy * s->pitch + sx] : 0;
    }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int tx = x + dx, ty = y + dy;
        if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
        int px = r.left + ox + tx, py = r.top + oy + ty;
        if (px >= 0 && py >= 0 && px < s->w && py < s->h) s->px[py * s->pitch + px] = tmp[y * w + x];
    }
    free(tmp);
    if (ru) memcpy(ru, &r, 8);
    if (!d->memory) g_screen_dirty = 1;
    ret_w(a, 1);
}

static void DrawText(ApiCall *a) {
    uint16_t hdc = arg_w(a); const char *s = arg_p(a); int16_t n = arg_sw(a); uint8_t *rp = arg_p(a); uint16_t fmt = arg_w(a);
    DC16 *d = gdi_dc(hdc);
    if (!d || !s || !rp) { ret_w(a, 0); return; }
    Rect16 r; memcpy(&r, rp, 8);
    int rr[4] = { r.left, r.top, r.right, r.bottom };
    GdiObj *f = gdi_obj(d->font, OBJ_FONT);
    const unsigned char *lf = f && !f->stock ? f->u.font.lf : NULL;
    unsigned char *mask = NULL;
    int h = host_text(lf, s, n, fmt, rr, (fmt & 0x400) ? NULL : &mask);
    if (fmt & 0x400) { r.right = (int16_t)rr[2]; r.bottom = (int16_t)rr[3]; memcpy(rp, &r, 8); ret_w(a, (uint16_t)h); return; }
    int w = r.right - r.left, hh = r.bottom - r.top;
    uint8_t fg = gdi_color_index(d, d->text_color), bg = gdi_color_index(d, d->bk_color);
    if (mask && w > 0 && hh > 0) {
        for (int y = 0; y < hh; y++) for (int x = 0; x < w; x++) {
            int ink = mask[y * w + x];
            if (ink) gdi_fill_rect(d, r.left + x, r.top + y, r.left + x + 1, r.top + y + 1, fg);
            else if (d->bk_mode == 2) gdi_fill_rect(d, r.left + x, r.top + y, r.left + x + 1, r.top + y + 1, bg);
        }
    }
    free(mask);
    ret_w(a, (uint16_t)h);
}

/* ---------------------------------------------------------------- classes API */
static void RegisterClass(ApiCall *a) {
    uint8_t *wc = arg_p(a);
    uint32_t np; memcpy(&np, wc + 22, 4);
    char nm[64];
    if ((np >> 16) == 0) snprintf(nm, sizeof nm, "#%u", np);
    else snprintf(nm, sizeof nm, "%s", (char *)x86_farptr(C, np));
    if (find_class(nm)) { ret_w(a, 0); return; }
    for (int i = 0; i < 32; i++) if (!classes[i].used) {
        Class16 *c = &classes[i];
        memset(c, 0, sizeof *c);
        c->used = 1; snprintf(c->name, sizeof c->name, "%s", nm);
        memcpy(&c->style, wc, 2); memcpy(&c->proc, wc + 2, 4);
        memcpy(&c->cls_extra, wc + 6, 2); memcpy(&c->wnd_extra, wc + 8, 2); memcpy(&c->hinst, wc + 10, 2);
        memcpy(&c->icon, wc + 12, 2); memcpy(&c->cursor, wc + 14, 2); memcpy(&c->brush, wc + 16, 2);
        memcpy(&c->menu, wc + 18, 4);
        c->atom = (uint16_t)(0xC000 + i);
        if (W.trace_api) fprintf(stderr, "[user] class %s style %04X brush %04X\n", c->name, c->style, c->brush);
        ret_w(a, c->atom); return;
    }
    ret_w(a, 0);
}
static void UnregisterClass(ApiCall *a) {
    const char *n = arg_p(a); arg_w(a);
    Class16 *c = n ? find_class(n) : NULL;
    if (c) c->used = 0;
    ret_w(a, c != NULL);
}
static void GetClassInfo(ApiCall *a) {
    arg_w(a); uint32_t np = arg_l(a); uint8_t *wc = arg_p(a);
    char nm[64];
    if ((np >> 16) == 0) snprintf(nm, sizeof nm, "#%u", np); else snprintf(nm, sizeof nm, "%s", (char *)x86_farptr(C, np));
    Class16 *c = find_class(nm);
    if (!c) { ret_w(a, 0); return; }
    if (wc) {
        memcpy(wc, &c->style, 2); memcpy(wc + 2, &c->proc, 4); memcpy(wc + 6, &c->cls_extra, 2);
        memcpy(wc + 8, &c->wnd_extra, 2); memcpy(wc + 10, &c->hinst, 2); memcpy(wc + 12, &c->icon, 2);
        memcpy(wc + 14, &c->cursor, 2); memcpy(wc + 16, &c->brush, 2); memcpy(wc + 18, &c->menu, 4);
        memcpy(wc + 22, &np, 4);
    }
    ret_w(a, 1);
}
static void GetClassWord(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); int16_t i = arg_sw(a);
    if (!w) { ret_w(a, 0); return; }
    Class16 *c = w->cls;
    switch (i) {
    case -10: ret_w(a, c->brush); return;
    case -12: ret_w(a, c->cursor); return;
    case -14: ret_w(a, c->icon); return;
    case -16: ret_w(a, c->hinst); return;
    case -18: ret_w(a, c->wnd_extra); return;
    case -20: ret_w(a, c->cls_extra); return;
    case -26: ret_w(a, c->style); return;
    }
    if (i >= 0 && i + 2 <= 64) { uint16_t v; memcpy(&v, c->extra + i, 2); ret_w(a, v); return; }
    ret_w(a, 0);
}
static void SetClassWord(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); int16_t i = arg_sw(a); uint16_t v = arg_w(a);
    if (!w) { ret_w(a, 0); return; }
    Class16 *c = w->cls;
    uint16_t *f = NULL;
    switch (i) {
    case -10: f = &c->brush; break; case -12: f = &c->cursor; break; case -14: f = &c->icon; break;
    case -16: f = &c->hinst; break; case -26: f = &c->style; break;
    }
    if (f) { uint16_t o = *f; *f = v; ret_w(a, o); return; }
    if (i >= 0 && i + 2 <= 64) { uint16_t o; memcpy(&o, c->extra + i, 2); memcpy(c->extra + i, &v, 2); ret_w(a, o); return; }
    ret_w(a, 0);
}
static void GetClassName(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); char *buf = arg_p(a); uint16_t n = arg_w(a);
    if (!w || !buf || !n) { ret_w(a, 0); return; }
    snprintf(buf, n, "%s", w->cls->name);
    ret_w(a, (uint16_t)strlen(buf));
}

/* ---------------------------------------------------------------- windows API */
static uint32_t scratch_far(X86 *c, const void *data, int len) {
    /* copy a structure below the caller's stack and return its far pointer */
    SP_ = (uint16_t)(SP_ - ((len + 1) & ~1));
    memcpy(c->mem + x86_lin(c, X86_SS, SP_), data, (size_t)len);
    return ((uint32_t)c->sreg[X86_SS] << 16) | SP_;
}

static void CreateWindow(ApiCall *a) {
    X86 *c = C;
    uint32_t cls_p = arg_l(a), name_p = arg_l(a), style = arg_l(a);
    int16_t x = arg_sw(a), y = arg_sw(a), w = arg_sw(a), h = arg_sw(a);
    uint16_t parent = arg_w(a), menu = arg_w(a), hinst = arg_w(a); uint32_t param = arg_l(a);
    char cname[64];
    if ((cls_p >> 16) == 0) snprintf(cname, sizeof cname, "#%u", cls_p); else snprintf(cname, sizeof cname, "%s", (char *)x86_farptr(c, cls_p));
    Class16 *cl = find_class(cname);
    if (!cl) { fprintf(stderr, "CreateWindow: unknown class %s\n", cname); ret_w(a, 0); return; }
    Wnd16 *wn = NULL;
    for (int i = 0; i < MAXWND; i++) if (!wnds[i].used) { wn = &wnds[i]; break; }
    if (!wn) { ret_w(a, 0); return; }
    memset(wn, 0, sizeof *wn);
    wn->used = 1; wn->cls = cl; wn->proc = cl->proc; wn->style = style & ~0x10000000u;
    if ((uint16_t)x == 0x8000) { x = 0; y = 0; }
    if ((uint16_t)w == 0x8000) { w = SCREEN_W; h = SCREEN_H; }
    wn->x = x; wn->y = y; wn->w = w; wn->h = h;
    wn->parent = (style & 0x40000000u) ? parent : 0;     /* WS_CHILD */
    wn->hinst = hinst; wn->id = menu;
    if (name_p) snprintf(wn->text, sizeof wn->text, "%s", (char *)x86_farptr(c, name_p));
    uint16_t hwnd = hwnd_of(wn);
    if (cl->style & 0x60) wn->own_dc = gdi_create_dc(hwnd, 0);   /* CS_OWNDC | CS_CLASSDC */
    if (!active_wnd && !wn->parent) active_wnd = hwnd;
    /* CREATESTRUCT on the caller's stack */
    uint8_t cs[32] = { 0 };
    memcpy(cs, &param, 4); memcpy(cs + 4, &hinst, 2); memcpy(cs + 6, &menu, 2); memcpy(cs + 8, &parent, 2);
    memcpy(cs + 10, &h, 2); memcpy(cs + 12, &w, 2); memcpy(cs + 14, &y, 2); memcpy(cs + 16, &x, 2);
    memcpy(cs + 18, &style, 4); memcpy(cs + 22, &name_p, 4); memcpy(cs + 26, &cls_p, 4);
    uint16_t sp0 = SP_;
    uint32_t csp = scratch_far(c, cs, 32);
    uint32_t ok = send(hwnd, 0x81, 0, csp);                   /* WM_NCCREATE */
    int16_t cr = ok ? (int16_t)send(hwnd, 0x01, 0, csp) : -1; /* WM_CREATE */
    SP_ = sp0;
    if (!ok || cr == -1) { if (wn->own_dc) gdi_free_dc(wn->own_dc); wn->used = 0; if (active_wnd == hwnd) active_wnd = 0; ret_w(a, 0); return; }
    send(hwnd, 0x05, 0, ((uint32_t)(uint16_t)wn->h << 16) | (uint16_t)wn->w);   /* WM_SIZE */
    send(hwnd, 0x03, 0, ((uint32_t)(uint16_t)wn->y << 16) | (uint16_t)wn->x);   /* WM_MOVE */
    if (style & 0x10000000u) {
        wn->visible = 1; wn->style |= 0x10000000u;
        send(hwnd, 0x18, 1, 0);
        invalidate(wn, NULL, 1);
    }
    ret_w(a, hwnd);
}

static void destroy(uint16_t h) {
    Wnd16 *w = wnd(h);
    if (!w) return;
    for (int i = 0; i < MAXWND; i++) if (wnds[i].used && wnds[i].parent == h) destroy(hwnd_of(&wnds[i]));
    send(h, 0x02, 0, 0);       /* WM_DESTROY */
    send(h, 0x82, 0, 0);       /* WM_NCDESTROY */
    if (w->own_dc) { gdi_free_dc(w->own_dc); w->own_dc = 0; }
    w->used = 0;
    if (focus_wnd == h) focus_wnd = 0;
    if (capture_wnd == h) capture_wnd = 0;
    if (active_wnd == h) active_wnd = 0;
}
static void DestroyWindow(ApiCall *a) { uint16_t h = arg_w(a); int ok = wnd(h) != NULL; destroy(h); ret_w(a, (uint16_t)ok); }

static void ShowWindow(ApiCall *a) {
    uint16_t h = arg_w(a), cmd = arg_w(a);
    Wnd16 *w = wnd(h);
    if (!w) { ret_w(a, 0); return; }
    int was = w->visible, show = cmd != 0;
    if (show != was) {
        w->visible = show;
        if (show) w->style |= 0x10000000u; else w->style &= ~0x10000000u;
        send(h, 0x18, (uint16_t)show, 0);                      /* WM_SHOWWINDOW */
        if (show && !w->parent) {
            active_wnd = h;
            send(h, 0x30F, 0, 0);                               /* WM_QUERYNEWPALETTE */
            send(h, 0x1C, 1, 0);                                /* WM_ACTIVATEAPP */
            send(h, 0x06, 1, 0);                                /* WM_ACTIVATE (WA_ACTIVE) */
            if (!focus_wnd) { focus_wnd = h; send(h, 0x07, 0, 0); }   /* WM_SETFOCUS */
        }
        if (show) invalidate(w, NULL, 1);
    }
    ret_w(a, (uint16_t)was);
}
static void SetWindowPos(ApiCall *a) {
    uint16_t h = arg_w(a); arg_w(a); int16_t x = arg_sw(a), y = arg_sw(a), cx = arg_sw(a), cy = arg_sw(a); uint16_t fl = arg_w(a);
    Wnd16 *w = wnd(h);
    if (!w) { ret_w(a, 0); return; }
    if (!(fl & 2)) { w->x = x; w->y = y; send(h, 0x03, 0, ((uint32_t)(uint16_t)y << 16) | (uint16_t)x); }
    if (!(fl & 1)) { w->w = cx; w->h = cy; send(h, 0x05, 0, ((uint32_t)(uint16_t)cy << 16) | (uint16_t)cx); }
    if (fl & 0x40) { w->visible = 1; w->style |= 0x10000000u; invalidate(w, NULL, 1); }
    if (fl & 0x80) { w->visible = 0; w->style &= ~0x10000000u; }
    ret_w(a, 1);
}
static void SetWindowLong(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); int16_t i = arg_sw(a); uint32_t v = arg_l(a);
    if (!w) { ret_l(a, 0); return; }
    uint32_t o = 0;
    switch (i) {
    case -4: o = w->proc; w->proc = v; break;
    case -16: o = w->style; w->style = v; break;
    case -20: o = w->exstyle; w->exstyle = v; break;
    default:
        if (i >= 0 && i + 4 <= 128) { memcpy(&o, w->extra + i, 4); memcpy(w->extra + i, &v, 4); }
    }
    ret_l(a, o);
}
static void IsWindowVisible(ApiCall *a) { Wnd16 *w = wnd(arg_w(a)); ret_w(a, (uint16_t)(w && w->visible)); }
static void GetClientRect(ApiCall *a) {
    uint16_t h = arg_w(a); uint8_t *p = arg_p(a);
    Wnd16 *w = wnd(h);
    Rect16 r = { 0, 0, (int16_t)(w ? w->w : SCREEN_W), (int16_t)(w ? w->h : SCREEN_H) };
    if (p) memcpy(p, &r, 8);
}
static void ClientToScreen(ApiCall *a) {
    uint16_t h = arg_w(a); int16_t *p = arg_p(a);
    int x, y, w, hh; user_window_origin(h, &x, &y, &w, &hh);
    if (p) { p[0] = (int16_t)(p[0] + x); p[1] = (int16_t)(p[1] + y); }
}
static void ScreenToClient(ApiCall *a) {
    uint16_t h = arg_w(a); int16_t *p = arg_p(a);
    int x, y, w, hh; user_window_origin(h, &x, &y, &w, &hh);
    if (p) { p[0] = (int16_t)(p[0] - x); p[1] = (int16_t)(p[1] - y); }
}
static void GetWindowText(ApiCall *a) {
    Wnd16 *w = wnd(arg_w(a)); uint32_t bp = arg_l(a); int16_t n = arg_sw(a);
    char *buf = bp ? x86_farptr(C, bp) : NULL;
    if (!buf || n <= 0) { ret_w(a, 0); return; }
    snprintf(buf, (size_t)n, "%s", w ? w->text : "");
    ret_w(a, (uint16_t)strlen(buf));
}
static void FindWindow(ApiCall *a) {
    uint32_t cp = arg_l(a), tp = arg_l(a);
    for (int i = 0; i < MAXWND; i++) {
        Wnd16 *w = &wnds[i];
        if (!w->used || w->parent) continue;
        if (cp && (cp >> 16) && _stricmp(w->cls->name, x86_farptr(C, cp))) continue;
        if (tp && strcmp(w->text, x86_farptr(C, tp))) continue;
        ret_w(a, hwnd_of(w)); return;
    }
    ret_w(a, 0);
}
static void EnumWindows(ApiCall *a) {
    uint32_t fn = arg_l(a), lp = arg_l(a);
    for (int i = 0; i < MAXWND; i++) {
        if (!wnds[i].used || wnds[i].parent) continue;
        uint16_t args[3] = { hwnd_of(&wnds[i]), (uint16_t)(lp >> 16), (uint16_t)lp };
        if (!(uint16_t)win16_callback(fn, args, 3)) break;
    }
    ret_w(a, 1);
}
static void GetDesktopWindow(ApiCall *a) { ret_w(a, HWND_DESKTOP_); }
static void SetFocus(ApiCall *a) {
    uint16_t h = arg_w(a), old = focus_wnd;
    if (h != focus_wnd && wnd(h)) {
        if (old) send(old, 0x08, h, 0);         /* WM_KILLFOCUS */
        focus_wnd = h;
        send(h, 0x07, old, 0);
    }
    ret_w(a, old);
}
static void SetActiveWindow(ApiCall *a) { uint16_t h = arg_w(a), old = active_wnd; if (wnd(h)) active_wnd = h; ret_w(a, old); }
static void SetCapture(ApiCall *a) { uint16_t h = arg_w(a), old = capture_wnd; capture_wnd = h; ret_w(a, old); }
static void ReleaseCapture(ApiCall *a) { capture_wnd = 0; }

/* ---------------------------------------------------------------- messages API */
static void DefWindowProc(ApiCall *a) {
    uint16_t h = arg_w(a), m = arg_w(a), wp = arg_w(a); uint32_t lp = arg_l(a);
    ret_l(a, def_window_proc(h, m, wp, lp));
}
static uint32_t def_window_proc(uint16_t h, uint16_t m, uint16_t wp, uint32_t lp) {
    Wnd16 *w = wnd(h);
    switch (m) {
    case 0x81: return 1;                                 /* WM_NCCREATE */
    case 0x10: destroy(h); return 0;                     /* WM_CLOSE */
    case 0x0F: {                                         /* WM_PAINT: validate */
        if (w) { w->upd = 0; w->upd_erase = 0; }
        return 0;
    }
    case 0x14: {                                         /* WM_ERASEBKGND */
        DC16 *d = gdi_dc(wp);
        if (!w || !d || !w->cls->brush) return 0;
        gdi_fill_rect(d, 0, 0, w->w, w->h, brush_index(d, w->cls->brush));
        return 1;
    }
    case 0x84: return 1;                                 /* WM_NCHITTEST: HTCLIENT */
    case 0x20:                                           /* WM_SETCURSOR: the class cursor in the client area */
        if (w && (lp & 0xFFFF) == 1 && w->cls->cursor) cur_cursor = w->cls->cursor;
        return 0;
    case 0x11: case 0x16: return 1;                      /* WM_QUERYENDSESSION */
    case 0x0112: if ((wp & 0xFFF0) == 0xF060) { send(h, 0x10, 0, 0); } return 0;   /* SC_CLOSE */
    }
    (void)lp;
    return 0;
}
static void SendMessage(ApiCall *a) {
    uint16_t h = arg_w(a), m = arg_w(a), wp = arg_w(a); uint32_t lp = arg_l(a);
    if (h == 0xFFFF) {
        for (int i = 0; i < MAXWND; i++) if (wnds[i].used && !wnds[i].parent) send(hwnd_of(&wnds[i]), m, wp, lp);
        ret_l(a, 0); return;
    }
    ret_l(a, send(h, m, wp, lp));
}
static void PostMessage(ApiCall *a) {
    uint16_t h = arg_w(a), m = arg_w(a), wp = arg_w(a); uint32_t lp = arg_l(a);
    win16_post_message(h, m, wp, lp);
    ret_w(a, 1);
}
static void CallWindowProc(ApiCall *a) {
    uint32_t fn = arg_l(a); uint16_t h = arg_w(a), m = arg_w(a), wp = arg_w(a); uint32_t lp = arg_l(a);
    ret_l(a, call_proc(fn, h, m, wp, lp));
}
static void PostQuitMessage(ApiCall *a) { quit_code = arg_w(a); quit_posted = 1; }

static void put_msg(uint8_t *p, const Msg16 *m) {
    memcpy(p, &m->hwnd, 2); memcpy(p + 2, &m->msg, 2); memcpy(p + 4, &m->wp, 2); memcpy(p + 6, &m->lp, 4);
    memcpy(p + 10, &m->time, 4); memcpy(p + 14, &m->x, 2); memcpy(p + 16, &m->y, 2);
}

static int filter_ok(const Msg16 *m, uint16_t hwnd, uint16_t lo, uint16_t hi) {
    if (hwnd && m->hwnd != hwnd) return 0;
    if (lo || hi) { if (m->msg < lo || m->msg > hi) return 0; }
    return 1;
}

static void PeekMessage(ApiCall *a) {
    uint8_t *mp = arg_p(a); uint16_t hwnd = arg_w(a), lo = arg_w(a), hi = arg_w(a), fl = arg_w(a);
    if (user_host.pump) user_host.pump();
    mm_poll();
    for (int i = qhead; i != qtail; i = (i + 1) & 255) {
        if (!filter_ok(&queue[i], hwnd, lo, hi)) continue;
        Msg16 m = queue[i];
        if (fl & 1) {             /* PM_REMOVE */
            for (int k = i; k != qhead; k = (k - 1) & 255) queue[k] = queue[(k - 1) & 255];
            qhead = (qhead + 1) & 255;
        }
        if (mp) put_msg(mp, &m);
        ret_w(a, 1); return;
    }
    if (quit_posted && (!lo && !hi)) {
        Msg16 m = { 0, 0x12, quit_code, 0, host_time_ms(), 0, 0 };
        if (mp) put_msg(mp, &m);
        if (fl & 1) quit_posted = 0;
        ret_w(a, 1); return;
    }
    for (int i = 0; i < MAXWND; i++) {          /* WM_PAINT for windows with an update region */
        Wnd16 *w = &wnds[i];
        if (!w->used || !w->upd || !w->visible) continue;
        Msg16 m = { hwnd_of(w), 0x0F, 0, 0, host_time_ms(), (int16_t)mouse_x, (int16_t)mouse_y };
        if (!filter_ok(&m, hwnd, lo, hi)) continue;
        if (mp) put_msg(mp, &m);
        ret_w(a, 1); return;
    }
    user_present_if_due();
    ret_w(a, 0);
}
static void TranslateMessage(ApiCall *a) {
    uint8_t *mp = arg_p(a);
    uint16_t msg = (uint16_t)(mp[2] | (mp[3] << 8)), vk = (uint16_t)(mp[4] | (mp[5] << 8));
    if (msg == 0x100) {
        /* the character for this key in the player's keyboard layout (Shift, Caps Lock) */
        int ch = host_key_char(vk, mp[8], keystate);
        if (ch > 0 && ch < 0x100) user_input_char(ch);
        ret_w(a, ch > 0); return;
    }
    ret_w(a, 0);
}
static void DispatchMessage(ApiCall *a) {
    uint8_t *mp = arg_p(a);
    uint16_t h = (uint16_t)(mp[0] | (mp[1] << 8)), m = (uint16_t)(mp[2] | (mp[3] << 8)), wp = (uint16_t)(mp[4] | (mp[5] << 8));
    uint32_t lp; memcpy(&lp, mp + 6, 4);
    if (m == 0x113 && lp) {          /* WM_TIMER with a callback */
        uint16_t args[4] = { h, m, wp, (uint16_t)host_time_ms() };
        win16_callback(lp, args, 4);
        ret_l(a, 0); return;
    }
    ret_l(a, send(h, m, wp, lp));
}

/* ---------------------------------------------------------------- input state */
static void GetKeyState(ApiCall *a) { uint16_t vk = arg_w(a); uint8_t s = keystate[vk & 255]; ret_w(a, (uint16_t)((s & 0x80 ? 0xFF80 : 0) | (s & 1))); }
static void GetCursorPos(ApiCall *a) { int16_t *p = arg_p(a); if (p) { p[0] = (int16_t)mouse_x; p[1] = (int16_t)mouse_y; } }
static void SetCursorPos(ApiCall *a) { mouse_x = arg_sw(a); mouse_y = arg_sw(a); }
static void ShowCursor(ApiCall *a) {
    uint16_t show = arg_w(a);
    cursor_count += show ? 1 : -1;
    if (user_host.set_cursor_visible) user_host.set_cursor_visible(cursor_count >= 0);
    ret_w(a, (uint16_t)cursor_count);
}
static uint16_t cur_cursor = 0x7F00;
static void SetCursor(ApiCall *a) { uint16_t h = arg_w(a), o = cur_cursor; cur_cursor = h; ret_w(a, o); }

/* Cursor images, decoded to ARGB for the host to draw over the frame. Handles 0x7000+ are the
 * game's own cursor resources; 0x7Fxx are system cursors (all drawn as the arrow). */
#define MAXCUR 32
static UserCursor cursors[MAXCUR];
static UserCursor arrow_cursor;

static void build_arrow(void) {
    static const char *art[] = {
        "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X", "X........X",
        "X.....XXXXX", "X..X..X", "X.X X..X", "XX  X..X", "X    X..X", "     X..X", "      X..X", "      X..X", "       XX" };
    UserCursor *c = &arrow_cursor;
    c->w = 32; c->h = 32; c->hx = 0; c->hy = 0;
    for (int y = 0; y < 19; y++)
        for (int x = 0; art[y][x]; x++)
            if (art[y][x] == 'X') c->argb[y * 32 + x] = 0xFF000000u;
            else if (art[y][x] == '.') c->argb[y * 32 + x] = 0xFFFFFFFFu;
}

/* Win16 cursor resource: hotspot (2 words), BITMAPINFOHEADER, 2 colours, XOR bits, AND bits */
static int decode_cursor(const uint8_t *r, uint32_t len, UserCursor *c) {
    if (len < 4 + 40 + 8) return -1;
    int16_t hx, hy; memcpy(&hx, r, 2); memcpy(&hy, r + 2, 2);
    const uint8_t *bi = r + 4;
    int32_t w, h2; uint16_t bpp; uint32_t hs;
    memcpy(&hs, bi, 4); memcpy(&w, bi + 4, 4); memcpy(&h2, bi + 8, 4); memcpy(&bpp, bi + 14, 2);
    int h = h2 / 2;
    if (hs != 40 || bpp != 1 || w <= 0 || w > 32 || h <= 0 || h > 32) return -1;
    int stride = ((w + 31) / 32) * 4;
    const uint8_t *xorb = bi + 40 + 8, *andb = xorb + stride * h;
    if ((uint32_t)(andb + stride * h - r) > len) return -1;
    memset(c, 0, sizeof *c);
    c->w = 32; c->h = 32; c->hx = hx; c->hy = hy;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int row = h - 1 - y;                    /* bottom-up DIB */
            int xo = (xorb[row * stride + x / 8] >> (7 - x % 8)) & 1;
            int an = (andb[row * stride + x / 8] >> (7 - x % 8)) & 1;
            uint32_t v;
            if (!an) v = xo ? 0xFFFFFFFFu : 0xFF000000u;  /* opaque white / black */
            else v = xo ? 0xFF000000u : 0;              /* inverted (shown black) / transparent */
            c->argb[y * 32 + x] = v;
        }
    return 0;
}

static uint16_t load_game_cursor(X86 *cpu, uint16_t hinst, uint32_t np) {
    static int ncur;
    NEMod *m = win16_module_by_handle(hinst);
    const char *name = (np >> 16) ? (const char *)x86_farptr(cpu, np) : NULL;
    uint16_t id = (uint16_t)np;
    uint32_t len;
    const uint8_t *g = ne_resource(m, 12, NULL, name ? 0 : id, name, &len);   /* RT_GROUP_CURSOR */
    if (ncur >= MAXCUR) return 0x7F00;
    UserCursor *c = &cursors[ncur];
    if (g && len >= 6 + 14) {
        uint16_t cnt, rid; memcpy(&cnt, g + 4, 2);
        memcpy(&rid, g + 6 + 12, 2);                     /* first entry's resource id */
        const uint8_t *r = cnt ? ne_resource(m, 1, NULL, rid, NULL, &len) : NULL;   /* RT_CURSOR */
        if (!r || decode_cursor(r, len, c)) *c = arrow_cursor;
    } else *c = arrow_cursor;
    return (uint16_t)(0x7000 + ncur++);
}

const UserCursor *user_current_cursor(void) {
    if (cursor_count < 0 || !cur_cursor) return NULL;
    if (!arrow_cursor.w) build_arrow();
    if (cur_cursor >= 0x7000 && cur_cursor < 0x7000 + MAXCUR && cursors[cur_cursor - 0x7000].w)
        return &cursors[cur_cursor - 0x7000];
    return &arrow_cursor;
}

static void LoadCursor(ApiCall *a) {
    uint16_t hinst = arg_w(a); uint32_t np = arg_l(a);
    if (!hinst) { ret_w(a, (uint16_t)(0x7F00 + (np & 0xFF))); return; }   /* system cursors */
    if (!arrow_cursor.w) build_arrow();
    ret_w(a, load_game_cursor(C, hinst, np));
}
static void LoadIcon(ApiCall *a) { arg_w(a); arg_l(a); static uint16_t next = 0x7800; ret_w(a, next++); }
static void DestroyCursor(ApiCall *a) { arg_w(a); ret_w(a, 1); }
static void DrawIcon(ApiCall *a) { arg_w(a); arg_w(a); arg_w(a); arg_w(a); ret_w(a, 1); }
static void MessageBeep(ApiCall *a) { arg_w(a); }

static void GetSystemMetrics(ApiCall *a) {
    int16_t i = arg_sw(a);
    int v = 0;
    switch (i) {
    case 0: case 16: v = SCREEN_W; break;
    case 1: v = SCREEN_H; break;
    case 17: v = SCREEN_H - 20; break;
    case 2: case 3: case 20: case 21: v = 16; break;
    case 4: v = 20; break;
    case 5: case 6: v = 1; break;
    case 7: case 8: v = 4; break;
    case 11: case 12: case 13: case 14: v = 32; break;
    case 15: v = 18; break;
    case 19: v = 1; break;
    case 32: case 33: v = 4; break;
    case 34: v = 100; break; case 35: v = 26; break;
    case 36: case 37: v = 4; break;
    }
    ret_w(a, (uint16_t)v);
}
static void SystemParametersInfo(ApiCall *a) {
    uint16_t act = arg_w(a), up = arg_w(a); uint8_t *pv = arg_p(a); arg_w(a);
    (void)up;
    if (act == 16 && pv) { pv[0] = 0; pv[1] = 0; ret_w(a, 1); return; }   /* SPI_GETSCREENSAVEACTIVE */
    ret_w(a, 0);    /* setting system parameters (wallpaper, ...) is not supported */
}

/* ---------------------------------------------------------------- rectangles */
static void SetRect(ApiCall *a) { int16_t *r = arg_p(a); int16_t l = arg_sw(a), t = arg_sw(a), rr = arg_sw(a), b = arg_sw(a); if (r) { r[0] = l; r[1] = t; r[2] = rr; r[3] = b; } }
static void OffsetRect(ApiCall *a) { int16_t *r = arg_p(a); int16_t x = arg_sw(a), y = arg_sw(a); if (r) { r[0] += x; r[2] += x; r[1] += y; r[3] += y; } }
static void InflateRect(ApiCall *a) { int16_t *r = arg_p(a); int16_t x = arg_sw(a), y = arg_sw(a); if (r) { r[0] -= x; r[2] += x; r[1] -= y; r[3] += y; } }
static void IntersectRect(ApiCall *a) {
    int16_t *d = arg_p(a), *p = arg_p(a), *q = arg_p(a);
    int16_t l = p[0] > q[0] ? p[0] : q[0], t = p[1] > q[1] ? p[1] : q[1];
    int16_t r = p[2] < q[2] ? p[2] : q[2], b = p[3] < q[3] ? p[3] : q[3];
    if (l >= r || t >= b) { l = t = r = b = 0; }
    d[0] = l; d[1] = t; d[2] = r; d[3] = b;
    ret_w(a, (uint16_t)(r > l));
}

/* ---------------------------------------------------------------- strings */
static int format16(X86 *c, char *out, int max, const char *fmt, ApiCall *va, uint32_t va_ptr) {
    int n = 0;
    uint32_t vp = va_ptr;
#define NEXT_W() (va ? arg_w(va) : (vp += 2, lrd16(c, x86_far(c, vp - 2))))
#define NEXT_L() (va ? arg_l(va) : (vp += 4, lrd32(c, x86_far(c, vp - 4))))
    for (const char *f = fmt; *f && n < max - 1; f++) {
        if (*f != '%') { out[n++] = *f; continue; }
        f++;
        if (*f == '%') { out[n++] = '%'; continue; }
        char spec[16] = "%"; int k = 1;
        while (*f && strchr("-#0 +", *f) && k < 6) spec[k++] = *f++;
        while (*f && isdigit((unsigned char)*f) && k < 10) spec[k++] = *f++;
        if (*f == '.') { spec[k++] = *f++; while (*f && isdigit((unsigned char)*f) && k < 13) spec[k++] = *f++; }
        int lng = 0;
        if (*f == 'l' || *f == 'L') { lng = 1; f++; }
        char conv = *f;
        char tmp[256];
        tmp[0] = 0;
        switch (conv) {
        case 'd': case 'i': {
            long v = lng ? (long)(int32_t)NEXT_L() : (long)(int16_t)NEXT_W();
            spec[k++] = 'l'; spec[k++] = 'd'; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, v); break;
        }
        case 'u': case 'x': case 'X': {
            unsigned long v = lng ? (unsigned long)NEXT_L() : (unsigned long)(uint16_t)NEXT_W();
            spec[k++] = 'l'; spec[k++] = conv; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, v); break;
        }
        case 'c': { spec[k++] = 'c'; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, (int)(uint8_t)NEXT_W()); break; }
        case 's': {
            uint32_t p = NEXT_L();
            spec[k++] = 's'; spec[k] = 0; snprintf(tmp, sizeof tmp, spec, p ? (char *)x86_farptr(c, p) : "(null)"); break;
        }
        default: tmp[0] = conv; tmp[1] = 0; break;
        }
        for (char *t = tmp; *t && n < max - 1; t++) out[n++] = *t;
        if (!*f) break;
    }
    out[n] = 0;
#undef NEXT_W
#undef NEXT_L
    return n;
}
static void wvsprintf(ApiCall *a) {
    char *out = arg_p(a); const char *fmt = arg_p(a); uint32_t vp = arg_l(a);
    ret_w(a, (uint16_t)format16(C, out, 1024, fmt, NULL, vp));
}
static void wsprintf(ApiCall *a) {
    char *out = arg_p(a); const char *fmt = arg_p(a);
    ret_w(a, (uint16_t)format16(C, out, 1024, fmt, a, 0));
}
static void lstrcmp(ApiCall *a) { const char *s = arg_p(a), *t = arg_p(a); int r = strcmp(s ? s : "", t ? t : ""); ret_w(a, (uint16_t)(r < 0 ? -1 : r > 0)); }
static void lstrcmpi(ApiCall *a) { const char *s = arg_p(a), *t = arg_p(a); int r = _stricmp(s ? s : "", t ? t : ""); ret_w(a, (uint16_t)(r < 0 ? -1 : r > 0)); }
static void AnsiLower(ApiCall *a) {
    uint32_t p = arg_l(a);
    if ((p >> 16) == 0) { ret_l(a, (uint32_t)tolower((int)(p & 0xFF))); return; }
    for (char *s = x86_farptr(C, p); *s; s++) *s = (char)tolower((unsigned char)*s);
    ret_l(a, p);
}
static void AnsiNext(ApiCall *a) { uint32_t p = arg_l(a); char *s = x86_farptr(C, p); ret_l(a, *s ? p + 1 : p); }
static void AnsiPrev(ApiCall *a) { uint32_t st = arg_l(a), p = arg_l(a); ret_l(a, p > st ? p - 1 : st); }

static void LoadString(ApiCall *a) {
    uint16_t hinst = arg_w(a), id = arg_w(a); char *buf = arg_p(a); int16_t n = arg_sw(a);
    NEMod *m = win16_module_by_handle(hinst);
    if (!m) m = W.exe;
    uint32_t sz;
    const uint8_t *r = ne_resource(m, 6, NULL, (uint16_t)((id >> 4) + 1), NULL, &sz);
    if (!r || !buf || n <= 0) { if (buf && n > 0) buf[0] = 0; ret_w(a, 0); return; }
    for (int i = 0; i < (id & 15); i++) r += 1 + r[0];
    int len = r[0] < n - 1 ? r[0] : n - 1;
    memcpy(buf, r + 1, (size_t)len); buf[len] = 0;
    ret_w(a, (uint16_t)len);
}

static void MessageBox(ApiCall *a) {
    arg_w(a); const char *text = arg_p(a), *cap = arg_p(a); uint16_t type = arg_w(a);
    fprintf(stderr, "[MessageBox] %s: %s\n", cap ? cap : "", text ? text : "");
    int r = user_host.message_box ? user_host.message_box(text ? text : "", cap ? cap : "", type) : 1;
    ret_w(a, (uint16_t)r);
}
static void InitApp(ApiCall *a) {
    arg_w(a);
    char p[600];
    snprintf(p, sizeof p, "%s/HYENA.TTF", W.game_dir);
    host_add_font(p);
    ret_w(a, 1);
}
/* installable drivers: none */
static void OpenDriver(ApiCall *a) { arg_p(a); arg_p(a); arg_l(a); ret_w(a, 0); }
static void CloseDriver(ApiCall *a) { arg_w(a); arg_l(a); arg_l(a); ret_l(a, 0); }
static void SendDriverMessage(ApiCall *a) { arg_w(a); arg_w(a); arg_l(a); arg_l(a); ret_l(a, 0); }

static const ApiReg user_regs[] = {
    { "MessageBox", MessageBox }, { "MessageBeep", MessageBeep }, { "GetKeyState", GetKeyState },
    { "DefWindowProc", DefWindowProc }, { "PeekMessage", PeekMessage }, { "PostMessage", PostMessage },
    { "SendMessage", SendMessage }, { "TranslateMessage", TranslateMessage }, { "DispatchMessage", DispatchMessage },
    { "CallWindowProc", CallWindowProc }, { "UpdateWindow", UpdateWindow }, { "InvalidateRect", InvalidateRect },
    { "ValidateRect", ValidateRect }, { "GetClassWord", GetClassWord }, { "SetClassWord", SetClassWord },
    { "SetWindowLong", SetWindowLong }, { "GetCursorPos", GetCursorPos }, { "LoadCursor", LoadCursor },
    { "LoadIcon", LoadIcon }, { "LoadString", LoadString }, { "GetSystemMetrics", GetSystemMetrics },
    { "SetCapture", SetCapture }, { "ReleaseCapture", ReleaseCapture }, { "SetFocus", SetFocus },
    { "ScrollDC", ScrollDC }, { "SetWindowPos", SetWindowPos }, { "SendDriverMessage", SendDriverMessage },
    { "OpenDriver", OpenDriver }, { "CloseDriver", CloseDriver }, { "ClientToScreen", ClientToScreen },
    { "GetDesktopWindow", GetDesktopWindow }, { "ScreenToClient", ScreenToClient }, { "GetClientRect", GetClientRect },
    { "GetWindowText", GetWindowText }, { "BeginPaint", BeginPaint }, { "EndPaint", EndPaint },
    { "UnregisterClass", UnregisterClass }, { "GetClassInfo", GetClassInfo }, { "CreateWindow", CreateWindow },
    { "ShowWindow", ShowWindow }, { "wvsprintf", wvsprintf }, { "wsprintf", wsprintf }, { "lstrcmp", lstrcmp },
    { "AnsiLower", AnsiLower }, { "DestroyCursor", DestroyCursor }, { "lstrcmpi", lstrcmpi },
    { "AnsiNext", AnsiNext }, { "AnsiPrev", AnsiPrev }, { "SystemParametersInfo", SystemParametersInfo },
    { "IsWindowVisible", IsWindowVisible }, { "InitApp", InitApp }, { "FindWindow", FindWindow },
    { "DestroyWindow", DestroyWindow }, { "EnumWindows", EnumWindows }, { "RegisterClass", RegisterClass },
    { "GetClassName", GetClassName }, { "SetActiveWindow", SetActiveWindow }, { "PostQuitMessage", PostQuitMessage },
    { "GetDC", GetDC }, { "ReleaseDC", ReleaseDC }, { "SetCursor", SetCursor }, { "SetCursorPos", SetCursorPos },
    { "ShowCursor", ShowCursor }, { "SetRect", SetRect }, { "OffsetRect", OffsetRect }, { "InflateRect", InflateRect },
    { "IntersectRect", IntersectRect }, { "FillRect", FillRect }, { "DrawIcon", DrawIcon }, { "DrawText", DrawText },
    { 0, 0 }
};

void api_user_register(void) { win16_register_all("USER", user_regs); }
