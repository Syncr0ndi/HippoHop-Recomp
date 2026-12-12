/* Hippo Hop - native Windows build.
 *
 * The game's own 16-bit code runs on this thread; it calls back into us through the USER hooks:
 * `pump` (from PeekMessage/GetMessage: read SDL input, hand it to the game as Windows messages)
 * and `present` (show the 640x480 8-bit screen with the current palette). The mouse cursor is
 * drawn by us over the frame, from the game's own cursor images.
 *
 * Keys: everything goes to the game (F11 is its "boss key"), except Alt+Enter (fullscreen).
 * Closing the window sends the game WM_CLOSE, like the original window's close box.
 *
 *   hippohop.exe [--setup <disc.iso>] [--game <folder>]
 */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include "config.h"
#include "gdi.h"
#include "setup.h"
#include "u8file.h"
#include "win16.h"
#include "x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TITLE "Hippo Hop"
#define HIPPO_VERSION "0.1.2"

extern void (*mm_wave_sink)(const uint8_t *data, uint32_t bytes, int rate, int channels, int bits);
extern void (*mm_wave_flush)(void);

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static uint32_t argb[SCREEN_W * SCREEN_H];
static int mouse_x = SCREEN_W / 2, mouse_y = SCREEN_H / 2, mouse_in;
static int cursor_moved;
static uint32_t last_render, last_pump, close_requested_at;
static int fullscreen, alt_down;
static Config cfg;
static X86 *cpu;

/* ---------------------------------------------------------------- video */
static void render(void) {
    const uint8_t *px = g_screen.px;
    for (int y = 0; y < SCREEN_H; y++) {
        const uint8_t *row = px + y * g_screen.pitch;
        uint32_t *out = argb + y * SCREEN_W;
        for (int x = 0; x < SCREEN_W; x++) out[x] = 0xFF000000u | g_syspal[row[x]];
    }
    const UserCursor *c = mouse_in ? user_current_cursor() : NULL;
    if (c) {
        int ox = mouse_x - c->hx, oy = mouse_y - c->hy;
        for (int y = 0; y < c->h; y++) {
            int sy = oy + y;
            if (sy < 0 || sy >= SCREEN_H) continue;
            for (int x = 0; x < c->w; x++) {
                int sx = ox + x;
                uint32_t v = c->argb[y * c->w + x];
                if (sx >= 0 && sx < SCREEN_W && (v >> 24)) argb[sy * SCREEN_W + sx] = v;
            }
        }
    }
    SDL_UpdateTexture(tex, NULL, argb, SCREEN_W * 4);
    SDL_RenderClear(ren);
    SDL_RenderCopy(ren, tex, NULL, NULL);
    SDL_RenderPresent(ren);
    last_render = SDL_GetTicks();
    cursor_moved = 0;
}

static void toggle_fullscreen(void) {
    fullscreen = !fullscreen;
    SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

/* ---------------------------------------------------------------- input */
static int vk_of(SDL_Keycode k, SDL_Scancode sc) {
    if (k >= SDLK_a && k <= SDLK_z) return 'A' + (k - SDLK_a);
    if (k >= SDLK_0 && k <= SDLK_9) return '0' + (k - SDLK_0);
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + (k - SDLK_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return 0x61 + (sc - SDL_SCANCODE_KP_1);
    switch (k) {
    case SDLK_BACKSPACE: return 0x08; case SDLK_TAB: return 0x09; case SDLK_RETURN: case SDLK_KP_ENTER: return 0x0D;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return 0x10; case SDLK_LCTRL: case SDLK_RCTRL: return 0x11;
    case SDLK_LALT: case SDLK_RALT: return 0x12; case SDLK_PAUSE: return 0x13; case SDLK_CAPSLOCK: return 0x14;
    case SDLK_ESCAPE: return 0x1B; case SDLK_SPACE: return 0x20; case SDLK_PAGEUP: return 0x21;
    case SDLK_PAGEDOWN: return 0x22; case SDLK_END: return 0x23; case SDLK_HOME: return 0x24;
    case SDLK_LEFT: return 0x25; case SDLK_UP: return 0x26; case SDLK_RIGHT: return 0x27; case SDLK_DOWN: return 0x28;
    case SDLK_INSERT: return 0x2D; case SDLK_DELETE: return 0x2E; case SDLK_KP_0: return 0x60;
    case SDLK_KP_MULTIPLY: return 0x6A; case SDLK_KP_PLUS: return 0x6B; case SDLK_KP_MINUS: return 0x6D;
    case SDLK_KP_PERIOD: return 0x6E; case SDLK_KP_DIVIDE: return 0x6F;
    case SDLK_SEMICOLON: return 0xBA; case SDLK_EQUALS: return 0xBB; case SDLK_COMMA: return 0xBC;
    case SDLK_MINUS: return 0xBD; case SDLK_PERIOD: return 0xBE; case SDLK_SLASH: return 0xBF;
    case SDLK_BACKQUOTE: return 0xC0; case SDLK_LEFTBRACKET: return 0xDB; case SDLK_BACKSLASH: return 0xDC;
    case SDLK_RIGHTBRACKET: return 0xDD; case SDLK_QUOTE: return 0xDE;
    }
    return 0;
}

/* PC keyboard scan code for the WM_KEYDOWN lParam */
static int pc_scancode(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        static const uint8_t az[26] = { 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C };
        return az[sc - SDL_SCANCODE_A];
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) return 0x02 + (sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F10) return 0x3B + (sc - SDL_SCANCODE_F1);
    switch (sc) {
    case SDL_SCANCODE_ESCAPE: return 0x01; case SDL_SCANCODE_BACKSPACE: return 0x0E; case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x1C; case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x1D;
    case SDL_SCANCODE_LSHIFT: return 0x2A; case SDL_SCANCODE_RSHIFT: return 0x36; case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39; case SDL_SCANCODE_UP: return 0x48; case SDL_SCANCODE_DOWN: return 0x50;
    case SDL_SCANCODE_LEFT: return 0x4B; case SDL_SCANCODE_RIGHT: return 0x4D; case SDL_SCANCODE_HOME: return 0x47;
    case SDL_SCANCODE_END: return 0x4F; case SDL_SCANCODE_PAGEUP: return 0x49; case SDL_SCANCODE_PAGEDOWN: return 0x51;
    case SDL_SCANCODE_INSERT: return 0x52; case SDL_SCANCODE_DELETE: return 0x53; default: return 0;
    }
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void handle(const SDL_Event *e) {
    switch (e->type) {
    case SDL_QUIT:
        if (!close_requested_at) { close_requested_at = SDL_GetTicks(); user_request_close(); }
        break;
    case SDL_MOUSEMOTION:
        mouse_x = clampi(e->motion.x, 0, SCREEN_W - 1); mouse_y = clampi(e->motion.y, 0, SCREEN_H - 1);
        mouse_in = 1; cursor_moved = 1;
        user_input_mouse(mouse_x, mouse_y, 0, 0);
        break;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
        int bit = e->button.button == SDL_BUTTON_LEFT ? 1 : e->button.button == SDL_BUTTON_RIGHT ? 2 : 0;
        mouse_x = clampi(e->button.x, 0, SCREEN_W - 1); mouse_y = clampi(e->button.y, 0, SCREEN_H - 1);
        if (bit) user_input_mouse(mouse_x, mouse_y, e->type == SDL_MOUSEBUTTONDOWN ? bit : 0, e->type == SDL_MOUSEBUTTONUP ? bit : 0);
        break;
    }
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_LEAVE) { mouse_in = 0; cursor_moved = 1; }
        else if (e->window.event == SDL_WINDOWEVENT_ENTER) { mouse_in = 1; cursor_moved = 1; }
        else if (e->window.event == SDL_WINDOWEVENT_EXPOSED) cursor_moved = 1;
        break;
    case SDL_KEYDOWN: case SDL_KEYUP: {
        SDL_Keycode k = e->key.keysym.sym;
        int down = e->type == SDL_KEYDOWN;
        if (k == SDLK_LALT || k == SDLK_RALT) alt_down = down;
        if (k == SDLK_RETURN && alt_down) { if (down && !e->key.repeat) toggle_fullscreen(); break; }
        int vk = vk_of(k, e->key.keysym.scancode);
        /* WM_CHAR comes from the game's own TranslateMessage call, as on Windows */
        if (vk) user_input_key(vk, down, pc_scancode(e->key.keysym.scancode));
        break;
    }
    }
}

/* Testing aids (environment variables):
 *   HIPPO_SHOTS=dir  HIPPO_SHOT_MS=n   save the window's frame (with cursor) every n ms (default 1000)
 *   HIPPO_INPUT="ms:move x y; ms:click x y; ms:key VK; ms:down VK; ms:up VK; ms:quit"   scripted input, ms after start
 *   HIPPO_STATS=1                      print presented frames per second */
#include "png_write.h"
#include "recomp.h"
static const char *shots_dir, *input_script;
static uint32_t shot_every = 1000, next_shot, t_start;
static void save_shot(uint32_t now) {
    char path[1200];
    snprintf(path, sizeof path, "%s/shot_%06u.png", shots_dir, now - t_start);
    png_write_argb(path, argb, SCREEN_W, SCREEN_H, 1);
}
static void run_script(uint32_t now) {
    while (input_script && *input_script) {
        unsigned ms; int x = 0, y = 0, used = 0; char cmd[16];
        if (sscanf(input_script, " %u:%15s%n", &ms, cmd, &used) < 2) { input_script = NULL; return; }
        if (now - t_start < ms) return;
        const char *p = input_script + used;
        int extra = 0;
        if (!strcmp(cmd, "move") || !strcmp(cmd, "click")) sscanf(p, " %d %d%n", &x, &y, &extra);
        else if (!strcmp(cmd, "key") || !strcmp(cmd, "down") || !strcmp(cmd, "up")) sscanf(p, " %d%n", &x, &extra);
        p += extra;
        if (!strcmp(cmd, "move")) { mouse_x = x; mouse_y = y; mouse_in = 1; cursor_moved = 1; user_input_mouse(x, y, 0, 0); }
        else if (!strcmp(cmd, "click")) {
            mouse_x = x; mouse_y = y; mouse_in = 1; cursor_moved = 1;
            user_input_mouse(x, y, 0, 0); user_input_mouse(x, y, 1, 0); user_input_mouse(x, y, 0, 1);
        } else if (!strcmp(cmd, "key")) { user_input_key(x, 1, 0); user_input_key(x, 0, 0); }
        else if (!strcmp(cmd, "down")) user_input_key(x, 1, 0);
        else if (!strcmp(cmd, "up")) user_input_key(x, 0, 0);
        else if (!strcmp(cmd, "quit")) { if (!close_requested_at) { close_requested_at = now; user_request_close(); } }
        while (*p == ' ' || *p == ';') p++;
        input_script = p;
    }
}

static unsigned pump_calls;
static void pump(void) {
    pump_calls++;
    uint32_t now = SDL_GetTicks();
    if (now - last_pump < 2) return;
    last_pump = now;
    SDL_Event e;
    while (SDL_PollEvent(&e)) handle(&e);
    if (input_script) run_script(now);
    if (shots_dir && now >= next_shot) { next_shot = now + shot_every; save_shot(now); }
    if (getenv("HIPPO_STATS")) {
        static uint32_t t0, f0; static unsigned p0; static unsigned long long i0;
        if (!t0) { t0 = now; f0 = g_frames; p0 = pump_calls; i0 = cpu->insns; }
        if (now - t0 >= 2000) {
            double s = (now - t0) / 1000.0;
            fprintf(stderr, "[stats] %.1f frames/s, %.0f message polls/s, %.1f M instructions/s\n",
                    (g_frames - f0) / s, (pump_calls - p0) / s, (cpu->insns - i0) / s / 1e6);
            t0 = now; f0 = g_frames; p0 = pump_calls; i0 = cpu->insns;
        }
    }
    if (cursor_moved && now - last_render >= 15) render();
    if (close_requested_at && now - close_requested_at > 4000) cpu->stop = 1;   /* the game didn't close */
}

static void present(void) { render(); }

static int message_box(const char *text, const char *caption, unsigned type) {
    (void)type;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, caption && *caption ? caption : TITLE, text, win);
    return 1;   /* IDOK */
}

/* ---------------------------------------------------------------- sound effects (waveOut) */
static SDL_AudioDeviceID adev;
static SDL_AudioStream *astream;
static int a_rate, a_ch, a_bits;
#define OUT_RATE 44100
static void wave_sink(const uint8_t *data, uint32_t bytes, int rate, int channels, int bits) {
    if (!adev) return;
    if (!astream || rate != a_rate || channels != a_ch || bits != a_bits) {
        if (astream) SDL_FreeAudioStream(astream);
        astream = SDL_NewAudioStream(bits == 8 ? AUDIO_U8 : AUDIO_S16LSB, (Uint8)channels, rate, AUDIO_S16SYS, 2, OUT_RATE);
        a_rate = rate; a_ch = channels; a_bits = bits;
        if (!astream) return;
    }
    SDL_AudioStreamPut(astream, data, (int)bytes);
    static int16_t buf[16384];
    int got;
    while ((got = SDL_AudioStreamGet(astream, buf, sizeof buf)) > 0) {
        int n = got / 2, vol = cfg.volume;
        if (vol != 100)
            for (int i = 0; i < n; i++) {
                int v = buf[i] * vol / 100;
                buf[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
        if (SDL_GetQueuedAudioSize(adev) < OUT_RATE * 4 * 2)   /* keep at most ~2 s queued */
            SDL_QueueAudio(adev, buf, (Uint32)got);
    }
}
static void wave_flush(void) {
    if (adev) SDL_ClearQueuedAudio(adev);
    if (astream) SDL_AudioStreamClear(astream);
}

/* ---------------------------------------------------------------- window icon */
/* HIPPO_ICON_DUMP=file.png (testing): read the big icon back from the window through Windows */
#include <SDL_syswm.h>
#include <windows.h>
static void dump_window_icon(const char *path) {
    SDL_SysWMinfo wi; SDL_VERSION(&wi.version);
    if (!SDL_GetWindowWMInfo(win, &wi)) return;
    HICON ic = (HICON)SendMessageW(wi.info.win.window, WM_GETICON, ICON_BIG, 0);
    ICONINFO ii;
    if (!ic || !GetIconInfo(ic, &ii)) { fprintf(stderr, "[icon] window has no icon\n"); return; }
    BITMAP bm; GetObject(ii.hbmColor, sizeof bm, &bm);
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = bm.bmWidth; bi.bmiHeader.biHeight = -bm.bmHeight;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    uint32_t *px = calloc((size_t)bm.bmWidth * bm.bmHeight, 4);
    HDC dc = GetDC(NULL);
    GetDIBits(dc, ii.hbmColor, 0, (UINT)bm.bmHeight, px, &bi, DIB_RGB_COLORS);
    ReleaseDC(NULL, dc);
    png_write_argb(path, px, bm.bmWidth, bm.bmHeight, 1);
    fprintf(stderr, "[icon] window icon %dx%d saved\n", (int)bm.bmWidth, (int)bm.bmHeight);
    free(px); DeleteObject(ii.hbmColor); DeleteObject(ii.hbmMask);
}
/* The window and taskbar show the game's own icon, read from the player's copy (the program's
 * icon group 1000; Win16 icon resources are DIBs with an AND mask, 1/4/8 bits per pixel). */
static void set_game_icon(NEMod *m) {
    uint32_t len;
    const uint8_t *g = ne_resource(m, 14, NULL, 1000, NULL, &len);       /* RT_GROUP_ICON */
    if (!g || len < 6 + 14) return;
    uint16_t cnt = (uint16_t)(g[4] | (g[5] << 8));
    int best = -1, best_score = -1;
    for (int i = 0; i < cnt && 6 + 14 * (i + 1) <= (int)len; i++) {
        const uint8_t *e = g + 6 + 14 * i;
        int w = e[0] ? e[0] : 256, bpp = e[6] | (e[7] << 8);
        if (w * 16 + bpp > best_score) { best_score = w * 16 + bpp; best = i; }
    }
    if (best < 0) return;
    const uint8_t *e = g + 6 + 14 * best;
    uint16_t id = (uint16_t)(e[12] | (e[13] << 8));
    const uint8_t *r = ne_resource(m, 3, NULL, id, NULL, &len);         /* RT_ICON */
    if (!r || len < 40) return;
    uint32_t hs; int32_t w, h2; uint16_t bpp;
    memcpy(&hs, r, 4); memcpy(&w, r + 4, 4); memcpy(&h2, r + 8, 4); memcpy(&bpp, r + 14, 2);
    int h = h2 / 2;
    if (hs != 40 || w <= 0 || w > 256 || h <= 0 || h > 256 || (bpp != 1 && bpp != 4 && bpp != 8)) return;
    int ncol = 1 << bpp, stride = ((w * bpp + 31) / 32) * 4, astride = ((w + 31) / 32) * 4;
    const uint8_t *pal = r + 40, *xorb = pal + 4 * ncol, *andb = xorb + stride * h;
    if ((uint32_t)(andb + astride * h - r) > len) return;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    for (int y = 0; y < h; y++) {
        int row = h - 1 - y;                                             /* bottom-up */
        uint32_t *out = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);
        for (int x = 0; x < w; x++) {
            int v = bpp == 8 ? xorb[row * stride + x]
                  : bpp == 4 ? (xorb[row * stride + x / 2] >> (x & 1 ? 0 : 4)) & 15
                  : (xorb[row * stride + x / 8] >> (7 - x % 8)) & 1;
            int transparent = (andb[row * astride + x / 8] >> (7 - x % 8)) & 1;
            const uint8_t *c = pal + 4 * v;
            out[x] = transparent ? 0 : 0xFF000000u | ((uint32_t)c[2] << 16) | ((uint32_t)c[1] << 8) | c[0];
        }
    }
    SDL_SetWindowIcon(win, s);
    SDL_FreeSurface(s);
    if (getenv("HIPPO_ICON_DUMP")) dump_window_icon(getenv("HIPPO_ICON_DUMP"));
}

/* ---------------------------------------------------------------- crash report */
static char crash_path[1100];
static void on_fatal(const char *report) {
    FILE *f = u8fopen(crash_path, "w");
    if (f) { fprintf(f, "Hippo Hop " HIPPO_VERSION " - crash report\n\n%s\n", report); fclose(f); }
    char msg[1600];
    snprintf(msg, sizeof msg,
             "The game ran into a problem it can't recover from and has to close.\n\n"
             "A short report was saved to:\n%s\n\nPlease send that file to the developer.", crash_path);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE, msg, win);
}

int main(int argc, char **argv) {
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1;
    }
    char *base = SDL_GetBasePath();
    if (!base) base = SDL_strdup("");
    snprintf(crash_path, sizeof crash_path, "%shippohop_crash.log", base);
    x86_fatal_hook = on_fatal;
    char ini[1100];
    snprintf(ini, sizeof ini, "%shippohop.ini", base);
    config_defaults(&cfg);
    if (!config_load(&cfg, ini)) config_save(&cfg, ini);

    char game_dir[1100] = "";
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--game")) snprintf(game_dir, sizeof game_dir, "%s", argv[i + 1]);
    if (!game_dir[0] && !launcher_prepare(base, argc, argv, game_dir, sizeof game_dir)) return 1;

    /* window: an integer multiple of 640x480 that fits the desktop (or the configured one) */
    int scale = cfg.window_scale;
    SDL_Rect usable;
    if (SDL_GetDisplayUsableBounds(0, &usable) != 0) usable = (SDL_Rect){ 0, 0, 1280, 1000 };
    if (!scale) {
        scale = 1;
        while (SCREEN_W * (scale + 1) <= usable.w && SCREEN_H * (scale + 1) + 40 <= usable.h) scale++;
    }
    fullscreen = cfg.fullscreen;
    win = SDL_CreateWindow(TITLE, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, SCREEN_W * scale, SCREEN_H * scale,
                           SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!win) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, cfg.smooth ? "linear" : "nearest");
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_RenderSetLogicalSize(ren, SCREEN_W, SCREEN_H);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, SCREEN_W, SCREEN_H);
    SDL_ShowCursor(SDL_DISABLE);     /* the game's cursor is drawn into the frame */
    SDL_StopTextInput();             /* no IME/text events: characters come from TranslateMessage */
    SDL_RenderClear(ren); SDL_RenderPresent(ren);

    SDL_AudioSpec want = { 0 }, have;
    want.freq = OUT_RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
    adev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (adev) SDL_PauseAudioDevice(adev, 0);
    mm_wave_sink = wave_sink;
    mm_wave_flush = wave_flush;

    /* the 16-bit machine */
    X86 *c = calloc(1, sizeof *c);
    c->mem = calloc(1, X86_MEM_SIZE);
    c->ldt = calloc(X86_LDT_SIZE, sizeof(X86Desc));
    if (!c->mem || !c->ldt) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE, "Out of memory.", win); return 1; }
    cpu = c;
    x87_init(c);
    c->cycles = 20000;
    win16_init(c, game_dir);
    user_host.pump = pump;
    user_host.present = present;
    user_host.message_box = message_box;
    char wdir[1200];
    snprintf(wdir, sizeof wdir, "%s/windows", game_dir);
    u8mkdir(wdir);

    NEMod *exe = ne_load("T&PHIPPC.EXE");
    if (!exe) {
        char msg[1400];
        snprintf(msg, sizeof msg, "Can't load the game program from\n%s", game_dir);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE, msg, win);
        return 1;
    }
    set_game_icon(exe);
    {   /* translate the game's code to C and compile it (TinyCC, ~0.3 s) */
        char err[4096];
        if (!recomp_prepare(c, err, sizeof err)) {
            char msg[4400];
            snprintf(msg, sizeof msg, "Could not build the game code.\n\n%s", err);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE, msg, win);
            return 1;
        }
    }
    if (ne_init_dlls()) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, TITLE, "The game's libraries failed to start.", win); return 1; }
    shots_dir = getenv("HIPPO_SHOTS");
    if (shots_dir) u8mkdir(shots_dir);
    if (getenv("HIPPO_SHOT_MS")) shot_every = (uint32_t)atoi(getenv("HIPPO_SHOT_MS"));
    input_script = getenv("HIPPO_INPUT");
    t_start = SDL_GetTicks();
    ne_start_exe(exe, "C:\\HIPPOHOP\\T&PHIPPC.BIN");   /* the original program icon's command line */
    x86_run(c);
    recomp_report(c);

    cfg.fullscreen = fullscreen;
    config_save(&cfg, ini);
    SDL_Quit();
    return W.exit_code;
}
