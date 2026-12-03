#include "iso9660.h"
#include "u8file.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static int rd_block(Iso *iso, uint32_t lba, uint8_t *buf, uint32_t n) {
    if (_fseeki64(iso->f, (long long)lba * iso->block, SEEK_SET)) return -1;
    return fread(buf, 1, n, iso->f) == n ? 0 : -1;
}
static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

int iso_open(Iso *iso, const char *path) {
    memset(iso, 0, sizeof *iso);
    iso->f = u8fopen(path, "rb");
    if (!iso->f) return -1;
    iso->block = 2048;
    uint8_t pvd[2048];
    for (uint32_t s = 16; s < 32; s++) {
        if (rd_block(iso, s, pvd, 2048)) break;
        if (memcmp(pvd + 1, "CD001", 5)) break;
        if (pvd[0] == 1) {
            iso->block = pvd[128] | (pvd[129] << 8);
            if (iso->block != 2048) break;
            memcpy(iso->volume, pvd + 40, 32);
            for (int i = 31; i >= 0 && iso->volume[i] == ' '; i--) iso->volume[i] = 0;
            iso->root_lba = le32(pvd + 156 + 2);
            iso->root_size = le32(pvd + 156 + 10);
            return 0;
        }
        if (pvd[0] == 255) break;
    }
    fclose(iso->f); iso->f = NULL;
    return -2;
}

void iso_close(Iso *iso) { if (iso->f) fclose(iso->f); iso->f = NULL; }

static void rec_name(const uint8_t *r, char *out) {
    int n = r[32];
    const uint8_t *s = r + 33;
    int k = 0;
    if (n == 1 && (s[0] == 0 || s[0] == 1)) { strcpy(out, s[0] ? ".." : "."); return; }
    for (int i = 0; i < n && k < 255; i++) {
        if (s[i] == ';') break;
        out[k++] = (char)s[i];
    }
    if (k && out[k - 1] == '.') k--;      /* "NAME." for files without extension */
    out[k] = 0;
}

typedef int (*rec_fn)(void *ctx, const uint8_t *rec, const char *name);

static int walk_dir(Iso *iso, uint32_t lba, uint32_t size, rec_fn fn, void *ctx) {
    uint8_t *buf = malloc(size ? size : 1);
    if (!buf || rd_block(iso, lba, buf, size)) { free(buf); return -1; }
    uint32_t p = 0;
    int rc = 1;
    while (p < size) {
        uint8_t len = buf[p];
        if (!len) { p = (p / iso->block + 1) * iso->block; continue; }   /* records don't cross blocks */
        char name[256];
        rec_name(buf + p, name);
        if (strcmp(name, ".") && strcmp(name, "..")) {
            rc = fn(ctx, buf + p, name);
            if (rc <= 0) break;
        }
        p += len;
    }
    free(buf);
    return rc;
}

typedef struct { const char *want; size_t wlen; uint32_t lba, size; int is_dir, found; } FindCtx;

static int find_cb(void *ctx, const uint8_t *rec, const char *name) {
    FindCtx *f = ctx;
    if (strlen(name) != f->wlen) return 1;
    for (size_t i = 0; i < f->wlen; i++)
        if (toupper((unsigned char)name[i]) != toupper((unsigned char)f->want[i])) return 1;
    f->lba = le32(rec + 2); f->size = le32(rec + 10); f->is_dir = (rec[25] & 2) != 0; f->found = 1;
    return 0;
}

static int resolve(Iso *iso, const char *path, uint32_t *lba, uint32_t *size, int *is_dir) {
    uint32_t cl = iso->root_lba, cs = iso->root_size;
    int dir = 1;
    while (*path == '/' || *path == '\\') path++;
    while (*path) {
        const char *e = path;
        while (*e && *e != '/' && *e != '\\') e++;
        if (!dir) return -1;
        FindCtx f = { path, (size_t)(e - path), 0, 0, 0, 0 };
        walk_dir(iso, cl, cs, find_cb, &f);
        if (!f.found) return -1;
        cl = f.lba; cs = f.size; dir = f.is_dir;
        path = e;
        while (*path == '/' || *path == '\\') path++;
    }
    *lba = cl; *size = cs; if (is_dir) *is_dir = dir;
    return 0;
}

int iso_find(Iso *iso, const char *path, uint32_t *lba, uint32_t *size) {
    int d;
    if (resolve(iso, path, lba, size, &d) || d) return -1;
    return 0;
}

uint8_t *iso_read(Iso *iso, const char *path, uint32_t *size) {
    uint32_t lba, sz;
    if (iso_find(iso, path, &lba, &sz)) return NULL;
    uint8_t *b = malloc(sz ? sz : 1);
    if (!b) return NULL;
    if (sz && rd_block(iso, lba, b, sz)) { free(b); return NULL; }
    *size = sz;
    return b;
}

typedef struct { void (*fn)(void *, const char *, uint32_t, int); void *ctx; } ListCtx;
static int list_cb(void *ctx, const uint8_t *rec, const char *name) {
    ListCtx *l = ctx;
    l->fn(l->ctx, name, le32(rec + 10), (rec[25] & 2) != 0);
    return 1;
}

int iso_list(Iso *iso, const char *dir, void (*fn)(void *, const char *, uint32_t, int), void *ctx) {
    uint32_t lba, sz; int d;
    if (resolve(iso, dir, &lba, &sz, &d) || !d) return -1;
    ListCtx l = { fn, ctx };
    return walk_dir(iso, lba, sz, list_cb, &l) < 0 ? -1 : 0;
}
