/* DOS (INT 21h / DOS3Call) and DPMI (INT 31h) services on top of host files. */
#include "win16.h"
extern unsigned (*host_virtual_clock)(void);
#include "u8file.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <windows.h>

#define MAXF 64
static FILE *files[MAXF];
static uint32_t dta;              /* far pointer */
static char cwd[128] = "\\HIPPOHOP";
static uint16_t last_error;

static void ok(X86 *c) { c->cf = 0; }
static void fail(X86 *c, uint16_t err) { c->cf = 1; AX_ = err; last_error = err; }

static const char *dsdx(X86 *c) { return (const char *)(c->mem + x86_lin(c, X86_DS, DX_)); }

/* make an absolute DOS path from what the program passed */
static void dos_abs(const char *in, char *out, size_t n) {
    if (isalpha((unsigned char)in[0]) && in[1] == ':') snprintf(out, n, "%s", in);
    else if (in[0] == '\\' || in[0] == '/') snprintf(out, n, "C:%s", in);
    else snprintf(out, n, "C:%s\\%s", cwd, in);
}

int dos_open_host(const char *dospath, const char *mode, FILE **fp) {
    char a[300], h[600];
    dos_abs(dospath, a, sizeof a);
    if (win16_host_path(a, h, sizeof h)) return -1;
    *fp = u8fopen(h, mode);
    if (W.trace_api) {
        fprintf(stderr, "[file] open \"%s\" -> \"%s\" (%s): %s (errno %d)", dospath, h, mode, *fp ? "ok" : "failed", *fp ? 0 : errno);
        if (!*fp) { fputs(" bytes:", stderr); for (const char *q = h; *q; q++) fprintf(stderr, " %02X", (unsigned char)*q); }
        fputs("\n", stderr);
    }
    return *fp ? 0 : -1;
}

static int new_handle(FILE *f) {
    for (int i = 5; i < MAXF; i++) if (!files[i]) { files[i] = f; return i; }
    fclose(f);
    return -1;
}

int dos_file_open(const char *path, int mode, int create) {
    FILE *f = NULL;
    const char *m = create ? "w+b" : ((mode & 3) == 0 ? "rb" : "r+b");
    if (dos_open_host(path, m, &f)) {
        if (!create && (mode & 3) != 0 && !dos_open_host(path, "w+b", &f)) {}
        if (!f) return -1;
    }
    return new_handle(f);
}
FILE *dos_file(int h) { return h >= 0 && h < MAXF ? files[h] : NULL; }
void dos_file_close(int h) { if (h >= 5 && h < MAXF && files[h]) { fclose(files[h]); files[h] = NULL; } }

/* ---------------------------------------------------------------- find first / next */
static HANDLE find_h = INVALID_HANDLE_VALUE;
static char find_pat[64];

static void put_find(X86 *c, WIN32_FIND_DATAA *fd) {
    uint8_t *d = x86_farptr(c, dta);
    memset(d + 0x15, 0, 0x2B - 0x15);
    d[0x15] = (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 0x10 : 0x20;
    uint32_t sz = fd->nFileSizeLow;
    memcpy(d + 0x1A, &sz, 4);
    char nm[13]; int k = 0;
    for (const char *s = fd->cAlternateFileName[0] ? fd->cAlternateFileName : fd->cFileName; *s && k < 12; s++)
        nm[k++] = (char)toupper((unsigned char)*s);
    nm[k] = 0;
    memcpy(d + 0x1E, nm, (size_t)k + 1);
}

static void find_next(X86 *c) {
    WIN32_FIND_DATAA fd;
    while (find_h != INVALID_HANDLE_VALUE && FindNextFileA(find_h, &fd)) {
        if (fd.cFileName[0] == '.') continue;
        put_find(c, &fd); ok(c); return;
    }
    fail(c, 0x12);
}

static void find_first(X86 *c) {
    char a[300], h[600];
    dos_abs(dsdx(c), a, sizeof a);
    if (win16_host_path(a, h, sizeof h)) { fail(c, 3); return; }
    if (find_h != INVALID_HANDLE_VALUE) FindClose(find_h);
    snprintf(find_pat, sizeof find_pat, "%s", a);
    WIN32_FIND_DATAA fd;
    find_h = FindFirstFileA(h, &fd);
    if (find_h == INVALID_HANDLE_VALUE) { fail(c, 2); return; }
    if (fd.cFileName[0] == '.') { find_next(c); return; }
    put_find(c, &fd); ok(c);
}

void win16_dos(X86 *c) {
    uint8_t ah = c->r[X86_AX].b.h;
    switch (ah) {
    case 0x0E: c->r[X86_AX].b.l = 26; ok(c); return;                     /* select drive */
    case 0x19: c->r[X86_AX].b.l = 2; ok(c); return;                      /* current drive = C: */
    case 0x1A: dta = ((uint32_t)c->sreg[X86_DS] << 16) | DX_; ok(c); return;
    case 0x2F: x86_load_seg(c, X86_ES, (uint16_t)(dta >> 16)); BX_ = (uint16_t)dta; ok(c); return;
    case 0x25: ok(c); return;                                            /* set vector: ignore */
    case 0x35: x86_load_seg(c, X86_ES, 0); BX_ = 0; ok(c); return;
    case 0x2A: if (host_virtual_clock) { CX_ = 1996; DX_ = 0x0B01; c->r[X86_AX].b.l = 5; ok(c); return; } else {
        time_t t = time(NULL); struct tm *tm = localtime(&t);
        CX_ = (uint16_t)(tm->tm_year + 1900); DX_ = (uint16_t)(((tm->tm_mon + 1) << 8) | tm->tm_mday);
        c->r[X86_AX].b.l = (uint8_t)tm->tm_wday; ok(c); return; }
    case 0x2C: if (host_virtual_clock) { unsigned ms = host_virtual_clock(), s = ms / 1000;
        CX_ = (uint16_t)((((12 + s / 3600) % 24) << 8) | (s / 60 % 60)); DX_ = (uint16_t)(((s % 60) << 8) | (ms % 1000 / 10)); ok(c); return; } else {
        SYSTEMTIME st; GetLocalTime(&st);
        CX_ = (uint16_t)((st.wHour << 8) | st.wMinute); DX_ = (uint16_t)((st.wSecond << 8) | (st.wMilliseconds / 10)); ok(c); return; }
    case 0x30: AX_ = 0x0005 | (0x00 << 8); AX_ = 0x0005; BX_ = 0; CX_ = 0; ok(c); return;   /* DOS 5.0 */
    case 0x33: c->r[X86_DX].b.l = 0; ok(c); return;
    case 0x36: AX_ = 64; BX_ = 0x7FFF; CX_ = 512; DX_ = 0xFFFF; ok(c); return;   /* plenty of free space */
    case 0x3B: { const char *p = dsdx(c); if (p[1] == ':') p += 2; snprintf(cwd, sizeof cwd, "%s", p); ok(c); return; }
    case 0x3C: case 0x5B: {
        int h = dos_file_open(dsdx(c), 2, 1);
        if (h < 0) fail(c, 3); else { AX_ = (uint16_t)h; ok(c); }
        return;
    }
    case 0x3D: {
        int h = dos_file_open(dsdx(c), c->r[X86_AX].b.l, 0);
        if (h < 0) fail(c, 2); else { AX_ = (uint16_t)h; ok(c); }
        return;
    }
    case 0x3E: if (!dos_file(BX_)) { if (BX_ < 5) { ok(c); return; } fail(c, 6); return; } dos_file_close(BX_); ok(c); return;
    case 0x3F: {
        FILE *f = dos_file(BX_);
        if (!f) { fail(c, 6); return; }
        if (x86_watch_len) x86_watch_check(c, x86_lin(c, X86_DS, DX_), CX_);
        size_t n = fread(c->mem + x86_lin(c, X86_DS, DX_), 1, CX_, f);
        AX_ = (uint16_t)n; ok(c); return;
    }
    case 0x40: {
        if (BX_ == 1 || BX_ == 2) { AX_ = CX_; ok(c); return; }
        FILE *f = dos_file(BX_);
        if (!f) { fail(c, 6); return; }
        if (CX_ == 0) { fflush(f); AX_ = 0; ok(c); return; }     /* truncate: not needed */
        size_t n = fwrite(c->mem + x86_lin(c, X86_DS, DX_), 1, CX_, f);
        AX_ = (uint16_t)n; ok(c); return;
    }
    case 0x41: {
        char a[300], h[600]; dos_abs(dsdx(c), a, sizeof a);
        if (win16_host_path(a, h, sizeof h) || remove(h)) fail(c, 2); else ok(c);
        return;
    }
    case 0x42: {
        FILE *f = dos_file(BX_);
        if (!f) { fail(c, 6); return; }
        long off = (long)(int32_t)(((uint32_t)CX_ << 16) | DX_);
        int wh = c->r[X86_AX].b.l == 0 ? SEEK_SET : c->r[X86_AX].b.l == 1 ? SEEK_CUR : SEEK_END;
        if (fseek(f, off, wh)) { fail(c, 0x19); return; }
        long p = ftell(f);
        AX_ = (uint16_t)p; DX_ = (uint16_t)(p >> 16); ok(c); return;
    }
    case 0x43: {
        char a[300], h[600]; dos_abs(dsdx(c), a, sizeof a);
        DWORD at = win16_host_path(a, h, sizeof h) ? INVALID_FILE_ATTRIBUTES : GetFileAttributesA(h);
        if (at == INVALID_FILE_ATTRIBUTES) { fail(c, 2); return; }
        if (c->r[X86_AX].b.l == 0) CX_ = (at & FILE_ATTRIBUTE_DIRECTORY) ? 0x10 : 0x20;
        ok(c); return;
    }
    case 0x44:
        if (c->r[X86_AX].b.l == 0) { DX_ = BX_ < 5 ? 0x80D3 : 0x0002; ok(c); return; }   /* device info */
        if (c->r[X86_AX].b.l == 8) { AX_ = 1; ok(c); return; }                            /* not removable */
        if (c->r[X86_AX].b.l == 9) { DX_ = 0; ok(c); return; }                            /* local drive */
        fail(c, 1); return;
    case 0x47: { uint8_t *d = c->mem + x86_lin(c, X86_DS, SI_); const char *p = cwd; while (*p == '\\') p++; strcpy((char *)d, p); ok(c); return; }
    case 0x4C: W.quit = 1; W.exit_code = c->r[X86_AX].b.l; c->stop = 1; return;
    case 0x4E: find_first(c); return;
    case 0x4F: find_next(c); return;
    case 0x57: if (c->r[X86_AX].b.l == 0) { CX_ = 0; DX_ = (16 << 9) | (10 << 5) | 21; } ok(c); return;
    case 0x59: AX_ = last_error; BX_ = 0; CX_ = 0; ok(c); return;
    case 0x29: { /* parse file name: unsupported -> invalid */ c->r[X86_AX].b.l = 0xFF; ok(c); return; }
    case 0x62: BX_ = W.psp_sel; ok(c); return;
    }
    x86_fatal(c, "unimplemented DOS function AH=%02X AL=%02X", ah, c->r[X86_AX].b.l);
}

/* ---------------------------------------------------------------- DPMI (subset) */
void win16_dpmi(X86 *c) {
    switch (AX_) {
    case 0x0000: {     /* allocate LDT descriptors */
        uint16_t s = sel_alloc(CX_ ? CX_ : 1);
        if (!s) { c->cf = 1; return; }
        for (unsigned k = 0; k < (CX_ ? CX_ : 1u); k++) sel_set((uint16_t)(s + 8 * k), 0, 0, DESC_DATA);
        AX_ = s; c->cf = 0; return;
    }
    case 0x0001: sel_free(BX_, 1); c->cf = 0; return;
    case 0x0003: AX_ = 8; c->cf = 0; return;
    case 0x0006: { uint32_t b = c->ldt[BX_ >> 3].base; CX_ = (uint16_t)(b >> 16); DX_ = (uint16_t)b; c->cf = 0; return; }
    case 0x0007: c->ldt[BX_ >> 3].base = ((uint32_t)CX_ << 16) | DX_; c->cf = 0; return;
    case 0x0008: c->ldt[BX_ >> 3].limit = ((uint32_t)CX_ << 16) | DX_; c->cf = 0; return;
    case 0x0009: c->cf = 0; return;
    case 0x000A: {
        uint16_t s = sel_alloc(1);
        X86Desc *src = &c->ldt[BX_ >> 3];
        sel_set(s, src->base, src->limit, DESC_DATA);
        AX_ = s; c->cf = 0; return;
    }
    case 0x0500: {     /* free memory information */
        uint8_t *p = c->mem + x86_lin(c, X86_ES, DI_);
        memset(p, 0xFF, 0x30);
        uint32_t fr = mem_free_bytes();
        memcpy(p, &fr, 4);
        c->cf = 0; return;
    }
    case 0x0600: case 0x0601: c->cf = 0; return;   /* lock / unlock linear region */
    }
    x86_fatal(c, "unimplemented DPMI function AX=%04X", AX_);
}
