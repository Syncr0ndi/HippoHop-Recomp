/* GDI on an 8-bit indexed display (plus USER's palette functions). */
#include "gdi.h"
#include "win16.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define C (a->c)

Surface g_screen;
uint32_t g_syspal[256];
int g_screen_dirty, g_palette_dirty;
uint32_t g_frames;

#define MAXOBJ 2048
#define MAXDC 64
#define OBJ_BASE 0x2000
#define DC_BASE 0x6000
static GdiObj objs[MAXOBJ];
static DC16 dcs[MAXDC];
static uint16_t stock[17];
static uint16_t cur_syspal_owner;    /* palette realised in the foreground */

static const uint32_t statics[20] = {
    0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xC0C0C0, 0xC0DCC0, 0xA6CAF0,
    0xFFFBF0, 0xA0A0A4, 0x808080, 0xFF0000, 0x00FF00, 0xFFFF00, 0x0000FF, 0xFF00FF, 0x00FFFF, 0xFFFFFF };

/* ---------------------------------------------------------------- objects */
GdiObj *gdi_obj(uint16_t h, int type) {
    unsigned i = (unsigned)(h - OBJ_BASE) / 2;
    if (h < OBJ_BASE || i >= MAXOBJ || objs[i].type == OBJ_FREE) return NULL;
    if (type && objs[i].type != type) return NULL;
    return &objs[i];
}
uint16_t gdi_new(int type) {
    for (int i = 1; i < MAXOBJ; i++) if (objs[i].type == OBJ_FREE) {
        memset(&objs[i], 0, sizeof objs[i]);
        objs[i].type = type;
        return (uint16_t)(OBJ_BASE + 2 * i);
    }
    return 0;
}
static void obj_delete(uint16_t h) {
    GdiObj *o = gdi_obj(h, 0);
    if (!o || o->stock) return;
    if (o->type == OBJ_BMP) free(o->u.bmp.s.px);
    o->type = OBJ_FREE;
}
uint16_t gdi_stock(int n) { return n >= 0 && n < 17 ? stock[n] : 0; }

static int nearest(uint32_t rgb, int lo, int hi) {
    int best = 0; long bd = 1L << 30;
    int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    for (int i = lo; i <= hi; i++) {
        uint32_t p = g_syspal[i];
        long dr = r - (long)((p >> 16) & 255), dg = g - (long)((p >> 8) & 255), db = b - (long)(p & 255);
        long d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) { bd = d; best = i; if (!d) break; }
    }
    return best;
}

void gdi_init(void) {
    g_screen.w = SCREEN_W; g_screen.h = SCREEN_H; g_screen.pitch = SCREEN_W;
    g_screen.px = calloc(SCREEN_W, SCREEN_H);
    for (int i = 0; i < 256; i++) g_syspal[i] = 0;
    for (int i = 0; i < 10; i++) { g_syspal[i] = statics[i]; g_syspal[246 + i] = statics[10 + i]; }
    /* stock objects */
    static const uint8_t grays[] = { 255, 192, 128, 64, 0 };
    for (int i = 0; i < 5; i++) { uint16_t h = gdi_new(OBJ_BRUSH); GdiObj *o = gdi_obj(h, 0); o->stock = 1; o->u.brush.color = grays[i] * 0x010101u; stock[i] = h; }
    { uint16_t h = gdi_new(OBJ_BRUSH); GdiObj *o = gdi_obj(h, 0); o->stock = 1; o->u.brush.style = 1; stock[5] = h; }
    for (int i = 0; i < 3; i++) { uint16_t h = gdi_new(OBJ_PEN); GdiObj *o = gdi_obj(h, 0); o->stock = 1; o->u.pen.color = i == 0 ? 0xFFFFFF : 0; o->u.pen.style = i == 2 ? 5 : 0; o->u.pen.width = 1; stock[6 + i] = h; }
    for (int i = 10; i <= 16; i++) {
        if (i == 15) {
            uint16_t h = gdi_new(OBJ_PAL); GdiObj *o = gdi_obj(h, 0); o->stock = 1; o->u.pal.n = 20;
            for (int k = 0; k < 20; k++) {
                uint32_t c = statics[k];
                o->u.pal.e[k][0] = (uint8_t)(c >> 16); o->u.pal.e[k][1] = (uint8_t)(c >> 8); o->u.pal.e[k][2] = (uint8_t)c;
                o->u.pal.map[k] = (uint8_t)(k < 10 ? k : 236 + k);
            }
            o->u.pal.realized = 1;
            stock[15] = h;
        } else { uint16_t h = gdi_new(OBJ_FONT); gdi_obj(h, 0)->stock = 1; stock[i] = h; }
    }
    { uint16_t h = gdi_new(OBJ_BMP); GdiObj *o = gdi_obj(h, 0); o->stock = 1; o->u.bmp.s.w = 1; o->u.bmp.s.h = 1; o->u.bmp.s.pitch = 4; o->u.bmp.s.px = calloc(1, 4); stock[9] = h; }
    g_palette_dirty = 1;
}

/* ---------------------------------------------------------------- DCs */
DC16 *gdi_dc(uint16_t hdc) {
    unsigned i = (unsigned)(hdc - DC_BASE) / 2;
    if (hdc < DC_BASE || i >= MAXDC || !dcs[i].used) return NULL;
    return &dcs[i];
}
uint16_t gdi_create_dc(uint16_t hwnd, int memory) {
    for (int i = 1; i < MAXDC; i++) if (!dcs[i].used) {
        DC16 *d = &dcs[i];
        memset(d, 0, sizeof *d);
        d->used = 1; d->hwnd = hwnd; d->memory = memory;
        d->pen = stock[7]; d->brush = stock[0]; d->font = stock[13]; d->pal = stock[15];
        d->bmp = memory ? stock[9] : 0;
        d->text_color = 0; d->bk_color = 0xFFFFFF; d->bk_mode = 2; d->rop2 = 13; d->stretch_mode = 1;
        return (uint16_t)(DC_BASE + 2 * i);
    }
    return 0;
}
void gdi_free_dc(uint16_t hdc) { DC16 *d = gdi_dc(hdc); if (d) d->used = 0; }

Surface *gdi_dc_surface(DC16 *d) {
    if (d->memory) { GdiObj *b = gdi_obj(d->bmp, OBJ_BMP); return b ? &b->u.bmp.s : NULL; }
    return &g_screen;
}
static void dc_origin(DC16 *d, int *ox, int *oy) {
    int x = 0, y = 0, w, h;
    if (!d->memory && d->hwnd) user_window_origin(d->hwnd, &x, &y, &w, &h);
    *ox = x + d->vp_x; *oy = y + d->vp_y;
}
/* visible rectangle on the surface: surface bounds, window client area, clip */
static Rect16 dc_bounds(DC16 *d, Surface *s) {
    Rect16 r = { 0, 0, (int16_t)s->w, (int16_t)s->h };
    if (!d->memory && d->hwnd) {
        int x, y, w, h;
        user_window_origin(d->hwnd, &x, &y, &w, &h);
        if (x > r.left) r.left = (int16_t)x;
        if (y > r.top) r.top = (int16_t)y;
        if (x + w < r.right) r.right = (int16_t)(x + w);
        if (y + h < r.bottom) r.bottom = (int16_t)(y + h);
    }
    if (d->has_clip) {
        if (d->clip.left > r.left) r.left = d->clip.left;
        if (d->clip.top > r.top) r.top = d->clip.top;
        if (d->clip.right < r.right) r.right = d->clip.right;
        if (d->clip.bottom < r.bottom) r.bottom = d->clip.bottom;
    }
    return r;
}

/* excluded rectangles (ExcludeClipRect), in surface coordinates */
static Rect16 excl[MAXDC][8];
static int nexcl[MAXDC];
static int dc_index(DC16 *d) { return (int)(d - dcs); }
static int excluded(DC16 *d, int x, int y) {
    int k = dc_index(d);
    for (int i = 0; i < nexcl[k]; i++)
        if (x >= excl[k][i].left && x < excl[k][i].right && y >= excl[k][i].top && y < excl[k][i].bottom) return 1;
    return 0;
}

static void mark_dirty(DC16 *d) { if (!d->memory) g_screen_dirty = 1; }

uint8_t gdi_color_index(DC16 *d, uint32_t cr) {
    GdiObj *p = gdi_obj(d->pal, OBJ_PAL);
    if ((cr >> 24) == 1) {          /* PALETTEINDEX */
        unsigned i = cr & 0xFFFF;
        return p && i < (unsigned)p->u.pal.n ? p->u.pal.map[i] : (uint8_t)i;
    }
    uint32_t rgb = ((cr & 0xFF) << 16) | (cr & 0xFF00) | ((cr >> 16) & 0xFF);
    if ((cr >> 24) == 2 && p) {     /* PALETTERGB: nearest in the logical palette */
        int best = 0; long bd = 1L << 30;
        for (int i = 0; i < p->u.pal.n; i++) {
            long dr = (long)p->u.pal.e[i][0] - ((rgb >> 16) & 255), dg = (long)p->u.pal.e[i][1] - ((rgb >> 8) & 255), db = (long)p->u.pal.e[i][2] - (rgb & 255);
            long dd = dr * dr + dg * dg + db * db;
            if (dd < bd) { bd = dd; best = i; }
        }
        return p->u.pal.map[best];
    }
    /* plain RGB: GDI only uses the 20 static colours for solid fills */
    int s = nearest(rgb, 0, 9), t = nearest(rgb, 246, 255);
    uint32_t ps = g_syspal[s], pt = g_syspal[t];
    long ds = 0, dt = 0;
    for (int k = 0; k < 24; k += 8) {
        long a = (long)((rgb >> k) & 255);
        ds += (a - (long)((ps >> k) & 255)) * (a - (long)((ps >> k) & 255));
        dt += (a - (long)((pt >> k) & 255)) * (a - (long)((pt >> k) & 255));
    }
    return (uint8_t)(ds <= dt ? s : t);
}

void gdi_fill_rect(DC16 *d, int x0, int y0, int x1, int y1, uint8_t idx) {
    Surface *s = gdi_dc_surface(d);
    if (!s || !s->px) return;
    int ox, oy; dc_origin(d, &ox, &oy);
    x0 += ox; x1 += ox; y0 += oy; y1 += oy;
    Rect16 b = dc_bounds(d, s);
    if (x0 < b.left) x0 = b.left;
    if (y0 < b.top) y0 = b.top;
    if (x1 > b.right) x1 = b.right;
    if (y1 > b.bottom) y1 = b.bottom;
    int ex = nexcl[dc_index(d)];
    for (int y = y0; y < y1; y++) {
        uint8_t *row = s->px + (size_t)y * s->pitch;
        if (!ex) { if (x1 > x0) memset(row + x0, idx, (size_t)(x1 - x0)); }
        else for (int x = x0; x < x1; x++) if (!excluded(d, x, y)) row[x] = idx;
    }
    mark_dirty(d);
}

/* ---------------------------------------------------------------- palette */
static void realize(GdiObj *p) {
    if (p->u.pal.n >= 256) {
        for (int i = 0; i < 256; i++) {
            uint32_t c = ((uint32_t)p->u.pal.e[i][0] << 16) | (p->u.pal.e[i][1] << 8) | p->u.pal.e[i][2];
            if (i >= 10 && i < 246) g_syspal[i] = c;
            p->u.pal.map[i] = (uint8_t)i;
        }
    } else {
        int next = 10;
        for (int i = 0; i < p->u.pal.n; i++) {
            uint32_t c = ((uint32_t)p->u.pal.e[i][0] << 16) | (p->u.pal.e[i][1] << 8) | p->u.pal.e[i][2];
            uint8_t fl = p->u.pal.e[i][3];
            if (fl & 2) { p->u.pal.map[i] = p->u.pal.e[i][0]; continue; }        /* PC_EXPLICIT */
            int st = -1;
            if (!(fl & 5)) for (int k = 0; k < 20; k++) if (statics[k] == c) st = k < 10 ? k : 236 + k;
            if (st >= 0) { p->u.pal.map[i] = (uint8_t)st; continue; }
            if (next < 246) { g_syspal[next] = c; p->u.pal.map[i] = (uint8_t)next++; }
            else p->u.pal.map[i] = (uint8_t)nearest(c, 0, 255);
        }
    }
    p->u.pal.realized = 1;
    g_palette_dirty = 1;
}

static void CreatePalette(ApiCall *a) {
    uint8_t *lp = arg_p(a);
    uint16_t h = gdi_new(OBJ_PAL);
    GdiObj *o = gdi_obj(h, 0);
    int n = lp[2] | (lp[3] << 8);
    if (n > 256) n = 256;
    o->u.pal.n = n;
    memcpy(o->u.pal.e, lp + 4, (size_t)n * 4);
    for (int i = 0; i < n; i++) o->u.pal.map[i] = (uint8_t)i;
    ret_w(a, h);
}
static void AnimatePalette(ApiCall *a) {
    uint16_t h = arg_w(a), start = arg_w(a), n = arg_w(a); uint8_t *e = arg_p(a);
    GdiObj *o = gdi_obj(h, OBJ_PAL);
    if (!o || !e) { ret_w(a, 0); return; }
    for (int i = 0; i < n && start + i < o->u.pal.n; i++) {
        uint8_t *d = o->u.pal.e[start + i];
        int reserved = (d[3] & 1) != 0;
        memcpy(d, e + 4 * i, 4);
        if (o->u.pal.realized && (reserved || (d[3] & 1)) && h == cur_syspal_owner) {
            g_syspal[o->u.pal.map[start + i]] = ((uint32_t)d[0] << 16) | (d[1] << 8) | d[2];
            g_palette_dirty = 1;
        }
    }
    ret_w(a, 1);
}
static void GetSystemPaletteEntries(ApiCall *a) {
    arg_w(a); uint16_t start = arg_w(a), n = arg_w(a); uint8_t *e = arg_p(a);
    if (e) for (int i = 0; i < n && start + i < 256; i++) {
        uint32_t c = g_syspal[start + i];
        e[4 * i] = (uint8_t)(c >> 16); e[4 * i + 1] = (uint8_t)(c >> 8); e[4 * i + 2] = (uint8_t)c; e[4 * i + 3] = 0;
    }
    ret_w(a, 256);
}
static void SelectPalette(ApiCall *a) {
    uint16_t hdc = arg_w(a), h = arg_w(a); arg_w(a);
    DC16 *d = gdi_dc(hdc);
    if (!d || !gdi_obj(h, OBJ_PAL)) { ret_w(a, 0); return; }
    uint16_t old = d->pal; d->pal = h;
    ret_w(a, old);
}
static void RealizePalette(ApiCall *a) {
    uint16_t hdc = arg_w(a);
    DC16 *d = gdi_dc(hdc);
    GdiObj *p = d ? gdi_obj(d->pal, OBJ_PAL) : NULL;
    if (!p) { ret_w(a, 0); return; }
    if (p->stock) { ret_w(a, 0); return; }
    uint32_t before[256];
    memcpy(before, g_syspal, sizeof before);
    realize(p);
    cur_syspal_owner = d->pal;
    int changed = memcmp(before, g_syspal, sizeof before) != 0;
    ret_w(a, (uint16_t)p->u.pal.n);
    /* Windows tells every top-level window that the system palette changed; programs repaint
     * themselves in response (wParam = the window that realised its palette) */
    static int in_notify;
    if (changed && !in_notify) {
        in_notify = 1;
        user_broadcast(0x311, d->hwnd, 0);          /* WM_PALETTECHANGED */
        in_notify = 0;
    }
}

/* ---------------------------------------------------------------- simple state */
static void SetBkColor(ApiCall *a) { DC16 *d = gdi_dc(arg_w(a)); uint32_t c = arg_l(a); if (!d) { ret_l(a, 0x80000000u); return; } ret_l(a, d->bk_color); d->bk_color = c; }
static void SetTextColor(ApiCall *a) { DC16 *d = gdi_dc(arg_w(a)); uint32_t c = arg_l(a); if (!d) { ret_l(a, 0x80000000u); return; } ret_l(a, d->text_color); d->text_color = c; }
static void SetBkMode(ApiCall *a) { DC16 *d = gdi_dc(arg_w(a)); uint16_t m = arg_w(a); if (!d) { ret_w(a, 0); return; } ret_w(a, (uint16_t)d->bk_mode); d->bk_mode = m; }
static void SetROP2(ApiCall *a) { DC16 *d = gdi_dc(arg_w(a)); uint16_t m = arg_w(a); if (!d) { ret_w(a, 0); return; } ret_w(a, (uint16_t)d->rop2); d->rop2 = m; }
static void SetStretchBltMode(ApiCall *a) { DC16 *d = gdi_dc(arg_w(a)); uint16_t m = arg_w(a); if (!d) { ret_w(a, 0); return; } ret_w(a, (uint16_t)d->stretch_mode); d->stretch_mode = m; }
static void GetViewportOrgEx(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a)); uint8_t *p = arg_p(a);
    if (!d) { ret_w(a, 0); return; }
    if (p) { int16_t x = (int16_t)d->vp_x, y = (int16_t)d->vp_y; memcpy(p, &x, 2); memcpy(p + 2, &y, 2); }
    ret_w(a, 1);
}
static void SetViewportOrgEx(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a)); int16_t x = arg_sw(a), y = arg_sw(a); uint8_t *p = arg_p(a);
    if (!d) { ret_w(a, 0); return; }
    if (p) { int16_t ox = (int16_t)d->vp_x, oy = (int16_t)d->vp_y; memcpy(p, &ox, 2); memcpy(p + 2, &oy, 2); }
    d->vp_x = x; d->vp_y = y;
    ret_w(a, 1);
}
static void SaveDC(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a));
    if (!d || d->nsaved == 8) { ret_w(a, 0); return; }
    __typeof__(d->saved[0]) *s = &d->saved[d->nsaved++];
    s->bmp = d->bmp; s->pen = d->pen; s->brush = d->brush; s->font = d->font; s->pal = d->pal;
    s->tc = d->text_color; s->bc = d->bk_color; s->bm = d->bk_mode; s->rop2 = d->rop2;
    s->vx = d->vp_x; s->vy = d->vp_y; s->clip = d->clip; s->has_clip = d->has_clip;
    ret_w(a, (uint16_t)d->nsaved);
}
static void RestoreDC(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a)); int16_t lvl = arg_sw(a);
    if (!d || !d->nsaved) { ret_w(a, 0); return; }
    int k = lvl < 0 ? d->nsaved + lvl : lvl - 1;
    if (k < 0 || k >= d->nsaved) { ret_w(a, 0); return; }
    __typeof__(d->saved[0]) *s = &d->saved[k];
    d->bmp = s->bmp; d->pen = s->pen; d->brush = s->brush; d->font = s->font; d->pal = s->pal;
    d->text_color = s->tc; d->bk_color = s->bc; d->bk_mode = s->bm; d->rop2 = s->rop2;
    d->vp_x = s->vx; d->vp_y = s->vy; d->clip = s->clip; d->has_clip = s->has_clip;
    d->nsaved = k;
    nexcl[dc_index(d)] = 0;
    ret_w(a, 1);
}
static void ExcludeClipRect(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a)); int16_t l = arg_sw(a), t = arg_sw(a), r = arg_sw(a), b = arg_sw(a);
    if (!d) { ret_w(a, 0); return; }
    int ox, oy; dc_origin(d, &ox, &oy);
    int k = dc_index(d);
    if (nexcl[k] < 8) excl[k][nexcl[k]++] = (Rect16){ (int16_t)(l + ox), (int16_t)(t + oy), (int16_t)(r + ox), (int16_t)(b + oy) };
    ret_w(a, 3);   /* COMPLEXREGION */
}
static void SelectClipRgn(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a)); uint16_t h = arg_w(a);
    if (!d) { ret_w(a, 0); return; }
    GdiObj *r = gdi_obj(h, OBJ_RGN);
    nexcl[dc_index(d)] = 0;
    if (r) { d->clip = r->u.rgn.r; d->has_clip = 1; } else d->has_clip = 0;
    ret_w(a, 2);   /* SIMPLEREGION */
}

/* ---------------------------------------------------------------- object creation */
static void CreatePen(ApiCall *a) {
    int16_t st = arg_sw(a), w = arg_sw(a); uint32_t c = arg_l(a);
    uint16_t h = gdi_new(OBJ_PEN); GdiObj *o = gdi_obj(h, 0);
    o->u.pen.style = st; o->u.pen.width = w; o->u.pen.color = c;
    ret_w(a, h);
}
static void CreateSolidBrush(ApiCall *a) {
    uint32_t c = arg_l(a);
    uint16_t h = gdi_new(OBJ_BRUSH); gdi_obj(h, 0)->u.brush.color = c;
    ret_w(a, h);
}
static void CreateFontIndirect(ApiCall *a) {
    uint8_t *lf = arg_p(a);
    uint16_t h = gdi_new(OBJ_FONT);
    if (lf) memcpy(gdi_obj(h, 0)->u.font.lf, lf, 50);
    ret_w(a, h);
}
static Surface new_surface(int w, int h) {
    Surface s; s.w = w; s.h = h; s.pitch = (w + 3) & ~3; s.px = calloc((size_t)s.pitch * (h ? h : 1), 1);
    return s;
}
static void CreateCompatibleBitmap(ApiCall *a) {
    arg_w(a); uint16_t w = arg_w(a), hh = arg_w(a);
    uint16_t h = gdi_new(OBJ_BMP);
    gdi_obj(h, 0)->u.bmp.s = new_surface(w, hh);
    ret_w(a, h);
}
static void CreateCompatibleDC(ApiCall *a) { arg_w(a); ret_w(a, gdi_create_dc(0, 1)); }
static void CreateDC(ApiCall *a) {
    const char *drv = arg_p(a); arg_p(a); arg_p(a); arg_p(a);
    if (drv && !_stricmp(drv, "DISPLAY")) { ret_w(a, gdi_create_dc(0, 0)); return; }
    ret_w(a, 0);     /* no printers */
}
static void DeleteDC(ApiCall *a) { uint16_t h = arg_w(a); gdi_free_dc(h); nexcl[(h - DC_BASE) / 2 % MAXDC] = 0; ret_w(a, 1); }
static void DeleteObject(ApiCall *a) { uint16_t h = arg_w(a); obj_delete(h); ret_w(a, 1); }
static void GetStockObject(ApiCall *a) { ret_w(a, gdi_stock(arg_w(a))); }
static void SelectObject(ApiCall *a) {
    uint16_t hdc = arg_w(a), h = arg_w(a);
    DC16 *d = gdi_dc(hdc); GdiObj *o = gdi_obj(h, 0);
    if (!d || !o) { ret_w(a, 0); return; }
    uint16_t old = 0;
    switch (o->type) {
    case OBJ_PEN: old = d->pen; d->pen = h; break;
    case OBJ_BRUSH: old = d->brush; d->brush = h; break;
    case OBJ_FONT: old = d->font; d->font = h; break;
    case OBJ_BMP: if (!d->memory) break; old = d->bmp; d->bmp = h; break;
    case OBJ_RGN: d->clip = o->u.rgn.r; d->has_clip = 1; old = 2; break;
    case OBJ_PAL: old = d->pal; d->pal = h; break;
    }
    ret_w(a, old);
}
static void GetObject(ApiCall *a) {
    uint16_t h = arg_w(a); int16_t n = arg_sw(a); uint8_t *p = arg_p(a);
    GdiObj *o = gdi_obj(h, 0);
    if (!o || !p) { ret_w(a, 0); return; }
    uint8_t t[50] = { 0 }; int len = 0;
    switch (o->type) {
    case OBJ_BMP: {
        Surface *s = &o->u.bmp.s;
        uint16_t v[4] = { 0, (uint16_t)s->w, (uint16_t)s->h, (uint16_t)((s->w + 1) & ~1) };
        memcpy(t, v, 8); t[8] = 1; t[9] = 8; len = 14; break;
    }
    case OBJ_PAL: { uint16_t c = (uint16_t)o->u.pal.n; memcpy(t, &c, 2); len = 2; break; }
    case OBJ_PEN: { uint16_t st = (uint16_t)o->u.pen.style, w = (uint16_t)o->u.pen.width; memcpy(t, &st, 2); memcpy(t + 2, &w, 2); memcpy(t + 6, &o->u.pen.color, 4); len = 10; break; }
    case OBJ_BRUSH: { uint16_t st = (uint16_t)o->u.brush.style; memcpy(t, &st, 2); memcpy(t + 2, &o->u.brush.color, 4); len = 8; break; }
    case OBJ_FONT: memcpy(t, o->u.font.lf, 50); len = 50; break;
    }
    if (n < len) len = n;
    memcpy(p, t, (size_t)len);
    ret_w(a, (uint16_t)len);
}

static void GetDeviceCaps(ApiCall *a) {
    arg_w(a); int16_t i = arg_sw(a);
    int v = 0;
    switch (i) {
    case 0: v = 0x30A; break;   case 2: v = 1; break;     case 4: v = 208; break;    case 6: v = 156; break;
    case 8: v = SCREEN_W; break; case 10: v = SCREEN_H; break; case 12: v = 8; break; case 14: v = 1; break;
    case 16: v = -1; break;     case 18: v = 100; break;  case 22: v = 0; break;     case 24: v = 20; break;
    case 26: v = 0; break;      case 36: v = 1; break;
    case 38: v = 0x0001 | 0x0008 | 0x0080 | 0x0100 | 0x0200 | 0x0800 | 0x2000; break;   /* BITBLT|BITMAP64|DI_BITMAP|PALETTE|DIBTODEV|BIGFONT|STRETCHDIB */
    case 40: case 42: v = 36; break; case 44: v = 51; break;
    case 88: case 90: v = 96; break;
    case 104: v = 256; break;   case 106: v = 20; break;  case 108: v = 18; break;
    }
    ret_w(a, (uint16_t)v);
}

/* ---------------------------------------------------------------- drawing */
static void Rectangle(ApiCall *a) {
    DC16 *d = gdi_dc(arg_w(a)); int16_t l = arg_sw(a), t = arg_sw(a), r = arg_sw(a), b = arg_sw(a);
    if (!d) { ret_w(a, 0); return; }
    GdiObj *br = gdi_obj(d->brush, OBJ_BRUSH), *pen = gdi_obj(d->pen, OBJ_PEN);
    int pw = pen && pen->u.pen.style != 5 ? 1 : 0;
    if (br && br->u.brush.style != 1) gdi_fill_rect(d, l + pw, t + pw, r - pw, b - pw, gdi_color_index(d, br->u.brush.color));
    if (pw) {
        uint8_t c = gdi_color_index(d, pen->u.pen.color);
        gdi_fill_rect(d, l, t, r, t + 1, c); gdi_fill_rect(d, l, b - 1, r, b, c);
        gdi_fill_rect(d, l, t, l + 1, b, c); gdi_fill_rect(d, r - 1, t, r, b, c);
    }
    ret_w(a, 1);
}

static uint8_t rop_apply(uint32_t rop, uint8_t s, uint8_t dst, uint8_t pat) {
    switch (rop) {
    case 0x00CC0020: return s;                      /* SRCCOPY */
    case 0x00EE0086: return s | dst;                /* SRCPAINT */
    case 0x008800C6: return s & dst;                /* SRCAND */
    case 0x00660046: return s ^ dst;                /* SRCINVERT */
    case 0x00440328: return s & (uint8_t)~dst;      /* SRCERASE */
    case 0x00330008: return (uint8_t)~s;            /* NOTSRCCOPY */
    case 0x00F00021: return pat;                    /* PATCOPY */
    case 0x005A0049: return pat ^ dst;              /* PATINVERT */
    case 0x00550009: return (uint8_t)~dst;          /* DSTINVERT */
    case 0x00000042: return 0;                      /* BLACKNESS */
    case 0x00FF0062: return 255;                    /* WHITENESS */
    case 0x00AA0029: return dst;                    /* nop */
    case 0x00B8074A: return (uint8_t)((s & pat) | (~s & dst));   /* PSDPxax-like used for masks */
    }
    return s;
}

static void BitBlt(ApiCall *a) {
    uint16_t hd = arg_w(a); int16_t x = arg_sw(a), y = arg_sw(a), w = arg_sw(a), h = arg_sw(a);
    uint16_t hs = arg_w(a); int16_t xs = arg_sw(a), ys = arg_sw(a); uint32_t rop = arg_l(a);
    DC16 *d = gdi_dc(hd), *s = gdi_dc(hs);
    if (!d) { ret_w(a, 0); return; }
    Surface *ds = gdi_dc_surface(d), *ss = s ? gdi_dc_surface(s) : NULL;
    if (!ds || !ds->px) { ret_w(a, 0); return; }
    int dox, doy, sox = 0, soy = 0;
    dc_origin(d, &dox, &doy);
    if (s) dc_origin(s, &sox, &soy);
    GdiObj *br = gdi_obj(d->brush, OBJ_BRUSH);
    uint8_t pat = br ? gdi_color_index(d, br->u.brush.color) : 0;
    Rect16 b = dc_bounds(d, ds);
    int ex = nexcl[dc_index(d)];
    for (int j = 0; j < h; j++) {
        int dy = y + doy + j, sy = ys + soy + j;
        if (dy < b.top || dy >= b.bottom) continue;
        if (ss && (sy < 0 || sy >= ss->h)) continue;
        uint8_t *drow = ds->px + (size_t)dy * ds->pitch;
        const uint8_t *srow = ss ? ss->px + (size_t)sy * ss->pitch : NULL;
        int x0 = 0, x1 = w;
        if (x + dox + x0 < b.left) x0 = b.left - (x + dox);
        if (x + dox + x1 > b.right) x1 = b.right - (x + dox);
        if (ss) { if (xs + sox + x0 < 0) x0 = -(xs + sox); if (xs + sox + x1 > ss->w) x1 = ss->w - (xs + sox); }
        if (rop == 0x00CC0020 && !ex && srow && x1 > x0) { memmove(drow + x + dox + x0, srow + xs + sox + x0, (size_t)(x1 - x0)); continue; }
        for (int i = x0; i < x1; i++) {
            int dx = x + dox + i;
            if (ex && excluded(d, dx, dy)) continue;
            uint8_t sv = srow ? srow[xs + sox + i] : 0;
            drow[dx] = rop_apply(rop, sv, drow[dx], pat);
        }
    }
    mark_dirty(d);
    ret_w(a, 1);
}

/* ---------------------------------------------------------------- DIBs */
typedef struct { int w, h, bpp, comp, topdown, ncolors; uint32_t hdr; const uint8_t *colors; } DibInfo;

static int dib_info(const uint8_t *bmi, DibInfo *di) {
    uint32_t sz; memcpy(&sz, bmi, 4);
    if (sz == 12) {         /* BITMAPCOREHEADER */
        di->w = bmi[4] | (bmi[5] << 8); di->h = bmi[6] | (bmi[7] << 8); di->bpp = bmi[10]; di->comp = 0; di->topdown = 0;
        di->ncolors = di->bpp <= 8 ? 1 << di->bpp : 0; di->hdr = 12; di->colors = bmi + 12;
        return 3;           /* RGBTRIPLE */
    }
    int32_t w, h; memcpy(&w, bmi + 4, 4); memcpy(&h, bmi + 8, 4);
    di->w = w; di->h = h < 0 ? -h : h; di->topdown = h < 0;
    di->bpp = bmi[14] | (bmi[15] << 8);
    uint32_t comp, used; memcpy(&comp, bmi + 16, 4); memcpy(&used, bmi + 32, 4);
    di->comp = (int)comp;
    di->ncolors = used ? (int)used : (di->bpp <= 8 ? 1 << di->bpp : 0);
    di->hdr = sz; di->colors = bmi + sz;
    return 4;
}

/* colour table -> system palette indices */
static void dib_map(DC16 *d, const DibInfo *di, int csize, int usage, uint8_t map[256]) {
    GdiObj *p = gdi_obj(d->pal, OBJ_PAL);
    for (int i = 0; i < 256; i++) map[i] = (uint8_t)i;
    if (usage == 1) {       /* DIB_PAL_COLORS: WORD indices into the DC's logical palette */
        for (int i = 0; i < di->ncolors && i < 256; i++) {
            uint16_t k = (uint16_t)(di->colors[2 * i] | (di->colors[2 * i + 1] << 8));
            map[i] = p && k < p->u.pal.n ? p->u.pal.map[k] : (uint8_t)k;
        }
        return;
    }
    for (int i = 0; i < di->ncolors && i < 256; i++) {
        const uint8_t *q = di->colors + csize * i;
        uint32_t rgb = ((uint32_t)q[2] << 16) | (q[1] << 8) | q[0];
        map[i] = (uint8_t)(g_syspal[i] == rgb ? i : nearest(rgb, 0, 255));
    }
}

/* decode one source row (DIB row index counted from the top) into 8-bit indices */
static uint8_t *dib_rows;      /* decoded image for RLE */


static void dib_decode_rle(const DibInfo *di, const uint8_t *bits) {
    free(dib_rows);

    dib_rows = calloc((size_t)di->w * di->h + 1, 1);
    int x = 0, y = 0;   /* y counted from the bottom */
    const uint8_t *p = bits;
    int rle4 = di->comp == 2;
    for (int guard = 0; guard < 8 * 1024 * 1024; guard++) {
        uint8_t n = *p++, v = *p++;
        if (n) {
            for (int i = 0; i < n; i++, x++)
                if (x < di->w && y < di->h) dib_rows[(size_t)(di->h - 1 - y) * di->w + x] = rle4 ? ((i & 1) ? v & 15 : v >> 4) : v;
        } else if (v == 0) { x = 0; y++; }
        else if (v == 1) break;
        else if (v == 2) { x += *p++; y += *p++; }
        else {
            for (int i = 0; i < v; i++, x++) {
                uint8_t c = rle4 ? ((i & 1) ? p[i / 2] & 15 : p[i / 2] >> 4) : p[i];
                if (x < di->w && y < di->h) dib_rows[(size_t)(di->h - 1 - y) * di->w + x] = c;
            }
            int bytes = rle4 ? (v + 1) / 2 : v;
            p += (bytes + 1) & ~1;
        }
    }
}

static inline uint8_t dib_px(const DibInfo *di, const uint8_t *bits, int x, int ytop) {
    if (di->comp == 1 || di->comp == 2) return dib_rows[(size_t)ytop * di->w + x];
    int stride = ((di->w * di->bpp + 31) / 32) * 4;
    int row = di->topdown ? ytop : di->h - 1 - ytop;
    const uint8_t *r = bits + (size_t)row * stride;
    switch (di->bpp) {
    case 8: return r[x];
    case 4: return (x & 1) ? r[x >> 1] & 15 : r[x >> 1] >> 4;
    case 1: return (r[x >> 3] >> (7 - (x & 7))) & 1;
    }
    return 0;
}

static int dib_draw(DC16 *d, int xd, int yd, int wd, int hd, int xs, int ys, int ws, int hs,
                    const uint8_t *bits, const uint8_t *bmi, int usage, uint32_t rop) {
    DibInfo di;
    int csize = dib_info(bmi, &di);
    if (di.bpp != 8 && di.bpp != 4 && di.bpp != 1) x86_fatal(W.c, "DIB with %d bits per pixel", di.bpp);
    if (di.comp == 1 || di.comp == 2) dib_decode_rle(&di, bits);
    else if (di.comp) x86_fatal(W.c, "DIB compression %d", di.comp);
    uint8_t map[256];
    dib_map(d, &di, csize, usage, map);
    Surface *s = gdi_dc_surface(d);
    if (!s || !s->px) return 0;
    int ox, oy; dc_origin(d, &ox, &oy);
    Rect16 b = dc_bounds(d, s);
    int ex = nexcl[dc_index(d)];
    int flipx = wd < 0, flipy = hd < 0;
    if (flipx) wd = -wd;
    if (flipy) hd = -hd;
    if (!wd || !hd || !ws || !hs) return 0;
    /* source rectangle: ys counts from the bottom of the DIB */
    int ytop0 = di.h - ys - hs;
    for (int j = 0; j < hd; j++) {
        int dy = yd + oy + j;
        if (dy < b.top || dy >= b.bottom) continue;
        int sj = (int)((long)j * hs / hd);
        if (flipy) sj = hs - 1 - sj;
        int sy = ytop0 + sj;
        if (sy < 0 || sy >= di.h) continue;
        uint8_t *drow = s->px + (size_t)dy * s->pitch;
        for (int i = 0; i < wd; i++) {
            int dx = xd + ox + i;
            if (dx < b.left || dx >= b.right) continue;
            if (ex && excluded(d, dx, dy)) continue;
            int si = (int)((long)i * ws / wd);
            if (flipx) si = ws - 1 - si;
            int sx = xs + si;
            if (sx < 0 || sx >= di.w) continue;
            uint8_t v = map[dib_px(&di, bits, sx, sy)];
            drow[dx] = rop == 0x00CC0020 ? v : rop_apply(rop, v, drow[dx], 0);
        }
    }
    mark_dirty(d);
    return hd;
}

static void StretchDIBits(ApiCall *a) {
    uint16_t hdc = arg_w(a);
    int16_t xd = arg_sw(a), yd = arg_sw(a), wd = arg_sw(a), hd = arg_sw(a);
    int16_t xs = arg_sw(a), ys = arg_sw(a), ws = arg_sw(a), hs = arg_sw(a);
    const uint8_t *bits = arg_p(a), *bmi = arg_p(a); uint16_t usage = arg_w(a); uint32_t rop = arg_l(a);
    DC16 *d = gdi_dc(hdc);
    if (!d || !bits || !bmi) { ret_w(a, 0); return; }
    ret_w(a, (uint16_t)dib_draw(d, xd, yd, wd, hd, xs, ys, ws, hs, bits, bmi, usage, rop));
}
static void SetDIBitsToDevice(ApiCall *a) {
    uint16_t hdc = arg_w(a);
    int16_t xd = arg_sw(a), yd = arg_sw(a), w = arg_sw(a), h = arg_sw(a), xs = arg_sw(a), ys = arg_sw(a);
    uint16_t start = arg_w(a), lines = arg_w(a);
    const uint8_t *bits = arg_p(a), *bmi = arg_p(a); uint16_t usage = arg_w(a);
    DC16 *d = gdi_dc(hdc);
    if (!d || !bits || !bmi) { ret_w(a, 0); return; }
    DibInfo di; dib_info(bmi, &di);
    if (getenv("HIPPO_DIBTRACE")) {
        int32_t bw, bh; memcpy(&bw, bmi + 4, 4); memcpy(&bh, bmi + 8, 4);
        uint32_t clr; memcpy(&clr, bmi + 32, 4);
        fprintf(stderr, "[dib] dst %d,%d %dx%d src %d,%d scans %u+%u hdr %u bi %dx%d bpp %d comp %d clrUsed %u usage %u\n",
                xd, yd, w, h, xs, ys, start, lines, di.hdr, bw, bh, di.bpp, di.comp, clr, usage);
    }
    if (start == 0 && lines >= di.h) {
        dib_draw(d, xd, yd, w, h, xs, ys, w, h, bits, bmi, usage, 0x00CC0020);
    } else {
        /* banded: the bits hold scan lines start..start+lines-1 (counted from the bottom) */
        uint8_t hdr[1064];
        memcpy(hdr, bmi, di.hdr + (usage == 1 ? 2 : 4) * (size_t)(di.ncolors > 256 ? 256 : di.ncolors));
        int32_t bh = lines; memcpy(hdr + 8, &bh, 4);
        int top = ys + h, lo = ys;
        if (lo < start) lo = start;
        if (top > start + lines) top = start + lines;
        if (top > lo) {
            int dy = yd + (ys + h - top);
            dib_draw(d, xd, dy, w, top - lo, xs, lo - start, w, top - lo, bits, hdr, usage, 0x00CC0020);
        }
    }
    ret_w(a, lines);
}
static void GetDIBits(ApiCall *a) {
    uint16_t hdc = arg_w(a), hbm = arg_w(a), start = arg_w(a), n = arg_w(a);
    uint8_t *bits = arg_p(a), *bmi = arg_p(a); uint16_t usage = arg_w(a);
    GdiObj *o = gdi_obj(hbm, OBJ_BMP);
    DC16 *d = gdi_dc(hdc);
    if (!o || !bmi) { ret_w(a, 0); return; }
    Surface *s = &o->u.bmp.s;
    int32_t w = s->w, h = s->h;
    memcpy(bmi + 4, &w, 4); memcpy(bmi + 8, &h, 4);
    bmi[12] = 1; bmi[13] = 0; bmi[14] = 8; bmi[15] = 0;
    memset(bmi + 16, 0, 24);
    uint32_t img = (uint32_t)(((w + 3) & ~3) * h); memcpy(bmi + 20, &img, 4);
    uint8_t *ct = bmi + 40;
    for (int i = 0; i < 256; i++) {
        if (usage == 1) { ct[2 * i] = (uint8_t)i; ct[2 * i + 1] = 0; }
        else { uint32_t c = g_syspal[i]; ct[4 * i] = (uint8_t)c; ct[4 * i + 1] = (uint8_t)(c >> 8); ct[4 * i + 2] = (uint8_t)(c >> 16); ct[4 * i + 3] = 0; }
    }
    (void)d;
    if (bits) {
        int stride = (w + 3) & ~3;
        for (int k = 0; k < n && start + k < h; k++)
            memcpy(bits + (size_t)k * stride, s->px + (size_t)(h - 1 - (start + k)) * s->pitch, (size_t)w);
    }
    ret_w(a, n);
}

/* ---------------------------------------------------------------- printing: no printer */
static void StartDoc(ApiCall *a) { arg_w(a); arg_p(a); ret_w(a, 0xFFFF); }
static void EndDoc(ApiCall *a) { arg_w(a); ret_w(a, 0xFFFF); }
static void StartPage(ApiCall *a) { arg_w(a); ret_w(a, 0xFFFF); }
static void EndPage(ApiCall *a) { arg_w(a); ret_w(a, 0xFFFF); }
static void AbortDoc(ApiCall *a) { arg_w(a); ret_w(a, 0xFFFF); }
static void SetAbortProc(ApiCall *a) { arg_w(a); arg_l(a); ret_w(a, 0xFFFF); }

static const ApiReg gdi_regs[] = {
    { "SetBkColor", SetBkColor }, { "SetBkMode", SetBkMode }, { "ExcludeClipRect", ExcludeClipRect },
    { "Rectangle", Rectangle }, { "SaveDC", SaveDC }, { "RestoreDC", RestoreDC }, { "BitBlt", BitBlt },
    { "CreatePalette", CreatePalette }, { "AnimatePalette", AnimatePalette },
    { "GetSystemPaletteEntries", GetSystemPaletteEntries }, { "StartDoc", StartDoc }, { "EndDoc", EndDoc },
    { "StartPage", StartPage }, { "EndPage", EndPage }, { "SetAbortProc", SetAbortProc }, { "AbortDoc", AbortDoc },
    { "SetROP2", SetROP2 }, { "StretchDIBits", StretchDIBits }, { "SelectClipRgn", SelectClipRgn },
    { "GetDIBits", GetDIBits }, { "SetDIBitsToDevice", SetDIBitsToDevice }, { "SelectObject", SelectObject },
    { "GetViewportOrgEx", GetViewportOrgEx }, { "SetViewportOrgEx", SetViewportOrgEx },
    { "CreateCompatibleBitmap", CreateCompatibleBitmap }, { "CreateCompatibleDC", CreateCompatibleDC },
    { "CreateDC", CreateDC }, { "CreateFontIndirect", CreateFontIndirect }, { "CreatePen", CreatePen },
    { "CreateSolidBrush", CreateSolidBrush }, { "DeleteDC", DeleteDC }, { "DeleteObject", DeleteObject },
    { "SetStretchBltMode", SetStretchBltMode }, { "GetDeviceCaps", GetDeviceCaps }, { "GetObject", GetObject },
    { "GetStockObject", GetStockObject }, { "SetTextColor", SetTextColor },
    { 0, 0 }
};

void api_gdi_register(void) {
    gdi_init();
    win16_register_all("GDI", gdi_regs);
    win16_register("USER", "SelectPalette", SelectPalette);
    win16_register("USER", "RealizePalette", RealizePalette);
}
