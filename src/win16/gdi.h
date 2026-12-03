/* Internal model of the 256-colour display and GDI objects (shared by api_gdi.c and api_user.c).
 * Every drawing surface is 8 bits per pixel; the screen has a 256-entry system palette. */
#pragma once
#include <stdint.h>

#define SCREEN_W 640
#define SCREEN_H 480

typedef struct { int w, h, pitch; uint8_t *px; } Surface;
typedef struct { int16_t left, top, right, bottom; } Rect16;

extern Surface g_screen;
extern uint32_t g_syspal[256];          /* 0x00RRGGBB */
extern int g_screen_dirty, g_palette_dirty;
extern uint32_t g_frames;               /* screen updates presented */

enum { OBJ_FREE = 0, OBJ_PEN, OBJ_BRUSH, OBJ_FONT, OBJ_PAL, OBJ_BMP, OBJ_RGN, OBJ_DC };

typedef struct {
    int type;
    int stock;
    union {
        struct { int style, width; uint32_t color; } pen;
        struct { int style; uint32_t color; } brush;
        struct { uint8_t lf[50]; } font;
        struct { int n; uint8_t e[256][4]; uint8_t map[256]; int realized; } pal;   /* e: R G B flags */
        struct { Surface s; } bmp;
        struct { Rect16 r; } rgn;
    } u;
} GdiObj;

typedef struct {
    int used;
    uint16_t hwnd;            /* window DC (0 = memory / screen) */
    int memory;
    uint16_t bmp, pen, brush, font, pal;
    uint32_t text_color, bk_color;
    int bk_mode, rop2, stretch_mode;
    int org_x, org_y;         /* device origin on the surface (window position) */
    int vp_x, vp_y;           /* viewport origin */
    Rect16 clip;              /* in surface coordinates; empty = whole surface */
    int has_clip;
    struct { uint16_t bmp, pen, brush, font, pal; uint32_t tc, bc; int bm, rop2, vx, vy; Rect16 clip; int has_clip; } saved[8];
    int nsaved;
} DC16;

GdiObj *gdi_obj(uint16_t h, int type);
uint16_t gdi_new(int type);
DC16 *gdi_dc(uint16_t hdc);
uint16_t gdi_create_dc(uint16_t hwnd, int memory);
void gdi_free_dc(uint16_t hdc);
Surface *gdi_dc_surface(DC16 *d);
uint8_t gdi_color_index(DC16 *d, uint32_t colorref);
void gdi_fill_rect(DC16 *d, int x0, int y0, int x1, int y1, uint8_t idx);   /* logical coordinates */
void gdi_init(void);
uint16_t gdi_stock(int n);

/* window geometry for DCs (api_user.c) */
int user_window_origin(uint16_t hwnd, int *x, int *y, int *w, int *h);
void user_broadcast(uint16_t msg, uint16_t wp, uint32_t lp);   /* SendMessage to every top-level window */
