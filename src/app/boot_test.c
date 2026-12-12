/* Headless boot test: loads the game's modules from a folder (or an .iso) and runs them under the
 * interpreter until the program exits or reaches something not implemented yet.
 *
 *   hippo_boot_test <game folder | disc.iso>
 *   hippo_boot_test --iso-list <disc.iso> [dir]
 *
 * Environment: HIPPO_APITRACE=1 (log every Windows call), HIPPO_LOADTRACE=1 (module layout).
 */
#include "gdi.h"
#include "iso9660.h"
#include "png_write.h"
#include "recomp.h"
#include "u8file.h"
#include "win16.h"
#include "x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *shots_dir;
static int shot_every = 30;
static unsigned shot_n;
static uint32_t frame_digest;
static unsigned max_frames;
static X86 *cpu;

/* headless presentation: digest of every frame, PNG every N frames */
static void present(void) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++) h = (h ^ g_screen.px[i]) * 16777619u;
    for (int i = 0; i < 256; i++) h = (h ^ g_syspal[i]) * 16777619u;
    frame_digest = h;
    if (getenv("HIPPO_DIGESTS") && g_frames % 25 == 0)
        printf("frame %5u digest %08X insns %llu interp %llu\n", g_frames, h, (unsigned long long)cpu->insns,
               (unsigned long long)cpu->interp_insns);
    if (max_frames && g_frames + 1 >= max_frames) cpu->stop = 1;
    if (shots_dir && (shot_n++ % (unsigned)shot_every) == 0) {
        static uint32_t argb[SCREEN_W * SCREEN_H];
        for (int i = 0; i < SCREEN_W * SCREEN_H; i++) argb[i] = 0xFF000000u | g_syspal[g_screen.px[i]];
        char path[600];
        snprintf(path, sizeof path, "%s/frame_%05u.png", shots_dir, g_frames);
        png_write_argb(path, argb, SCREEN_W, SCREEN_H, 1);
    }
}

/* HIPPO_LZWDUMP=dir: dump inputs and output of JUNGR02's image decoder (1:265A .. 1:26D1)
 * for checking the interpreter against tools/debug/lzw_ref.py */
static const char *lzw_dir;
static int lzw_n;
static uint32_t lzw_dst, lzw_outsize;
static uint16_t lzw_cs;
static void dumpf(const char *name, int n, const void *p, size_t len) {
    char path[600];
    snprintf(path, sizeof path, "%s/%03d_%s.bin", lzw_dir, n, name);
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(p, 1, len, f); fclose(f); }
}
static void on_brk(X86 *c) {
    static int calls;
    if (c->ip == 0x265A) {
        calls++;
        if (getenv("HIPPO_LZWLOG"))
            fprintf(stderr, "[lzw] call %d len %u out %u frame %u\n", calls, rd32(c, X86_SS, (uint16_t)(SP_ + 2)),
                    rd32(c, X86_SS, (uint16_t)(SP_ + 6)), g_frames);
    }
    if (lzw_n >= 400 || (getenv("HIPPO_LZWSKIP") && calls <= atoi(getenv("HIPPO_LZWSKIP")))) return;
    if (c->ip == 0x265A) {
        uint16_t sp = SP_;
        uint32_t len = rd32(c, X86_SS, (uint16_t)(sp + 2)), outsize = rd32(c, X86_SS, (uint16_t)(sp + 6));
        uint32_t src = rd32(c, X86_SS, (uint16_t)(sp + 10)), dst = rd32(c, X86_SS, (uint16_t)(sp + 14));
        uint16_t st = rd16(c, X86_SS, (uint16_t)(sp + 18));
        lzw_dst = dst; lzw_outsize = outsize;
        dumpf("in", lzw_n, x86_farptr(c, src), len);
        dumpf("state", lzw_n, c->mem + x86_lin(c, X86_DS, st), 0x40);
        uint16_t gs = rd16(c, X86_DS, (uint16_t)(st + 2));
        dumpf("gs", lzw_n, c->mem + x86_sel_base(c, gs), 0x10000);
        uint32_t meta[3] = { len, outsize, (uint32_t)(int32_t)(int16_t)0 };
        dumpf("meta", lzw_n, meta, sizeof meta);
    } else if (c->ip == 0x26D1 && lzw_outsize) {
        dumpf("out", lzw_n, x86_farptr(c, lzw_dst), lzw_outsize);
        lzw_n++; lzw_outsize = 0;
    }
}

/* HIPPO_WAV=file.wav: record everything the game sends to waveOut (format of the first buffer) */
extern void (*mm_wave_sink)(const uint8_t *data, uint32_t bytes, int rate, int channels, int bits);
static FILE *wav_f;
static uint32_t wav_bytes;
static int wav_rate, wav_ch, wav_bits;
static void wav_header(void) {
    uint8_t h[44];
    uint32_t v;
    memcpy(h, "RIFF", 4); v = 36 + wav_bytes; memcpy(h + 4, &v, 4); memcpy(h + 8, "WAVEfmt ", 8);
    v = 16; memcpy(h + 16, &v, 4);
    uint16_t s = 1; memcpy(h + 20, &s, 2); s = (uint16_t)wav_ch; memcpy(h + 22, &s, 2);
    v = (uint32_t)wav_rate; memcpy(h + 24, &v, 4); v = (uint32_t)(wav_rate * wav_ch * wav_bits / 8); memcpy(h + 28, &v, 4);
    s = (uint16_t)(wav_ch * wav_bits / 8); memcpy(h + 32, &s, 2); s = (uint16_t)wav_bits; memcpy(h + 34, &s, 2);
    memcpy(h + 36, "data", 4); memcpy(h + 40, &wav_bytes, 4);
    fseek(wav_f, 0, SEEK_SET); fwrite(h, 1, 44, wav_f); fseek(wav_f, 0, SEEK_END);
}
static void wav_sink(const uint8_t *d, uint32_t n, int rate, int ch, int bits) {
    if (!wav_rate) { wav_rate = rate; wav_ch = ch; wav_bits = bits; wav_header(); }
    if (rate != wav_rate || ch != wav_ch || bits != wav_bits) return;
    fwrite(d, 1, n, wav_f); wav_bytes += n; wav_header();
}

static void list_cb(void *ctx, const char *name, uint32_t size, int is_dir) {
    (void)ctx;
    printf("%-14s %10u %s\n", name, size, is_dir ? "<DIR>" : "");
}

/* HIPPO_DETERMINISTIC=1: every clock the game reads is derived from the instruction count, so
 * runs are repeatable (interpreter vs recompiled code must then match frame for frame) */
extern unsigned (*host_virtual_clock)(void);
static unsigned virtual_clock(void) { return (unsigned)(cpu->insns / 50000); }

/* HIPPO_INPUT="ms:click x y; ms:down VK; ms:up VK; ms:key VK" scripted input, delivered from
 * PeekMessage (the pump hook) when the game clock (virtual in deterministic mode) passes ms */
extern unsigned host_time_ms(void);
static const char *input_script;
static unsigned input_t0;
static unsigned input_next;      /* time of the next event (parsed once) */
/* HIPPO_STOP_MS=n: stop after n ms of game time; HIPPO_CHECK_MS=n: print a checkpoint (screen
 * digest, instruction count) every n ms of game time, even when the picture doesn't change */
static unsigned stop_ms, check_ms, next_check;
static void pump(void) {
    unsigned now = host_time_ms() - input_t0;
    if (check_ms && now >= next_check) {
        uint32_t h = 2166136261u;
        for (int i = 0; i < SCREEN_W * SCREEN_H; i++) h = (h ^ g_screen.px[i]) * 16777619u;
        for (int i = 0; i < 256; i++) h = (h ^ g_syspal[i]) * 16777619u;
        printf("t %7u screen %08X frames %u insns %llu interp %llu\n", next_check, h, g_frames,
               (unsigned long long)cpu->insns, (unsigned long long)cpu->interp_insns);
        next_check += check_ms;
    }
    if (stop_ms && now >= stop_ms) cpu->stop = 1;
    if (now < input_next) return;
    while (input_script && *input_script) {
        unsigned ms; int x = 0, y = 0, used = 0, extra = 0; char cmd[16];
        if (sscanf(input_script, " %u:%15s%n", &ms, cmd, &used) < 2) { input_script = NULL; return; }
        if (now < ms) { input_next = ms; return; }
        const char *p = input_script + used;
        if (!strcmp(cmd, "click") || !strcmp(cmd, "move")) sscanf(p, " %d %d%n", &x, &y, &extra);
        else sscanf(p, " %d%n", &x, &extra);
        p += extra;
        if (!strcmp(cmd, "move")) user_input_mouse(x, y, 0, 0);
        else if (!strcmp(cmd, "click")) { user_input_mouse(x, y, 0, 0); user_input_mouse(x, y, 1, 0); user_input_mouse(x, y, 0, 1); }
        else if (!strcmp(cmd, "down")) user_input_key(x, 1, 0);
        else if (!strcmp(cmd, "up")) user_input_key(x, 0, 0);
        else if (!strcmp(cmd, "key")) { user_input_key(x, 1, 0); user_input_key(x, 0, 0); }
        while (*p == ' ' || *p == ';') p++;
        input_script = p;
    }
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "--iso-list")) {
        Iso iso;
        if (iso_open(&iso, argv[2])) { fprintf(stderr, "can't open ISO %s\n", argv[2]); return 1; }
        printf("volume: %s\n", iso.volume);
        int rc = iso_list(&iso, argc > 3 ? argv[3] : "", list_cb, NULL);
        iso_close(&iso);
        return rc ? 1 : 0;
    }
    if (argc < 2) { fprintf(stderr, "usage: %s <game folder>\n", argv[0]); return 2; }

    X86 *c = calloc(1, sizeof *c);
    c->mem = calloc(1, X86_MEM_SIZE);
    c->ldt = calloc(X86_LDT_SIZE, sizeof(X86Desc));
    if (!c->mem || !c->ldt) { fprintf(stderr, "out of memory\n"); return 1; }
    x87_init(c);
    x86_watch_setup();
    cpu = c;
    if (getenv("HIPPO_DETERMINISTIC")) host_virtual_clock = virtual_clock;
    if (getenv("HIPPO_FRAMES")) max_frames = (unsigned)atoi(getenv("HIPPO_FRAMES"));
    c->cycles = 20000;

    win16_init(c, argv[1]);
    shots_dir = getenv("HIPPO_SHOTS");
    if (getenv("HIPPO_SHOT_EVERY")) shot_every = atoi(getenv("HIPPO_SHOT_EVERY"));
    if (shots_dir) u8mkdir(shots_dir);
    user_host.present = present;
    input_script = getenv("HIPPO_INPUT");
    if (getenv("HIPPO_STOP_MS")) stop_ms = (unsigned)atoi(getenv("HIPPO_STOP_MS"));
    if (getenv("HIPPO_CHECK_MS")) check_ms = next_check = (unsigned)atoi(getenv("HIPPO_CHECK_MS"));
    setvbuf(stdout, NULL, _IONBF, 0);      /* checkpoints survive a killed run */
    user_host.pump = pump; input_t0 = host_time_ms();
    char wdir[600];
    snprintf(wdir, sizeof wdir, "%s/windows", argv[1]);
    u8mkdir(wdir);

    NEMod *exe = ne_load("T&PHIPPC.EXE");
    if (!exe) { fprintf(stderr, "can't load T&PHIPPC.EXE from %s\n", argv[1]); return 1; }
    printf("modules loaded: %d\n", W.nmods);
    for (int i = 0; i < W.nmods; i++)
        printf("  %-9s %s hinst %04X%s\n", W.mods[i]->name, W.mods[i]->is_system ? "system" : W.mods[i]->file,
               W.mods[i]->hinst, W.mods[i]->is_dll ? "" : " (exe)");
    if (getenv("HIPPO_WAV") && (wav_f = fopen(getenv("HIPPO_WAV"), "wb"))) mm_wave_sink = wav_sink;
    clock_t t0 = clock();
    lzw_dir = getenv("HIPPO_LZWDUMP");
    if (lzw_dir) {
        NEMod *r = win16_find_module("JUNGR02");
        u8mkdir(lzw_dir);
        lzw_cs = r->seg[1].sel;
        c->brk[0] = ((uint32_t)lzw_cs << 16) | 0x265A;
        c->brk[1] = ((uint32_t)lzw_cs << 16) | 0x26D1;
        c->nbrk = 2; c->on_brk = on_brk;
    }
    {
        char err[4096];
        if (!recomp_prepare(c, err, sizeof err)) { fprintf(stderr, "recompiler: %s\n", err); return 1; }
    }
    if (ne_init_dlls()) return 1;
    printf("DLLs initialised\n");
    /* same command line as the original installer's program icon */
    ne_start_exe(exe, "C:\\HIPPOHOP\\T&PHIPPC.BIN");
    x86_run(c);
    recomp_report(c);
    printf("program ended: exit code %d, %llu instructions (%llu interpreted), %.2f s, %u frames, last frame digest %08X\n",
           W.exit_code, (unsigned long long)c->insns, (unsigned long long)c->interp_insns,
           (double)(clock() - t0) / CLOCKS_PER_SEC, g_frames, frame_digest);
    return 0;
}
