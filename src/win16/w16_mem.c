/* Win16 memory: linear allocator over the flat buffer, LDT selectors, global and local heaps.
 *
 * Global handles are the block's first selector (GlobalLock(h) = h:0). Huge blocks (> 64 KB)
 * get consecutive selectors 8 apart, each based 64 KB further on, as Windows 3.1 does
 * (__AHINCR = 8); the first selector's limit covers the whole block, so 32-bit offsets work too.
 */
#include "win16.h"
#include <stdlib.h>
#include <string.h>

static X86 *C;

/* ---------------------------------------------------------------- linear blocks */
typedef struct { uint32_t base, size; uint8_t used; } Blk;
static Blk *blk;
static int nblk, capblk;

#define LIN_START 0x10000u

void mem_init(X86 *c) {
    C = c;
    capblk = 1024; nblk = 1;
    blk = calloc((size_t)capblk, sizeof *blk);
    blk[0].base = LIN_START; blk[0].size = X86_MEM_SIZE - LIN_START; blk[0].used = 0;
}

static void blk_insert(int at, Blk b) {
    if (nblk == capblk) { capblk *= 2; blk = realloc(blk, (size_t)capblk * sizeof *blk); }
    memmove(blk + at + 1, blk + at, (size_t)(nblk - at) * sizeof *blk);
    blk[at] = b; nblk++;
}

uint32_t lin_alloc(uint32_t size) {
    size = (size + 15) & ~15u;
    if (!size) size = 16;
    for (int i = 0; i < nblk; i++) {
        if (blk[i].used || blk[i].size < size) continue;
        uint32_t base = blk[i].base;
        if (blk[i].size > size) {
            Blk rest = { base + size, blk[i].size - size, 0 };
            blk[i].size = size;
            blk_insert(i + 1, rest);
        }
        blk[i].used = 1;
        memset(C->mem + base, 0, size);
        return base;
    }
    return 0;
}

void lin_free(uint32_t lin) {
    for (int i = 0; i < nblk; i++) {
        if (blk[i].base != lin || !blk[i].used) continue;
        blk[i].used = 0;
        if (i + 1 < nblk && !blk[i + 1].used) {
            blk[i].size += blk[i + 1].size;
            memmove(blk + i + 1, blk + i + 2, (size_t)(nblk - i - 2) * sizeof *blk); nblk--;
        }
        if (i > 0 && !blk[i - 1].used) {
            blk[i - 1].size += blk[i].size;
            memmove(blk + i, blk + i + 1, (size_t)(nblk - i - 1) * sizeof *blk); nblk--;
        }
        return;
    }
}

uint32_t mem_free_bytes(void) {
    uint32_t n = 0;
    for (int i = 0; i < nblk; i++) if (!blk[i].used) n += blk[i].size;
    return n;
}

/* ---------------------------------------------------------------- selectors */
static uint8_t sel_used[X86_LDT_SIZE];

uint16_t sel_alloc(unsigned count) {
    if (!count) count = 1;
    for (unsigned i = 16; i + count <= X86_LDT_SIZE; i++) {     /* low indices stay unused */
        unsigned k = 0;
        while (k < count && !sel_used[i + k]) k++;
        if (k == count) {
            for (k = 0; k < count; k++) { sel_used[i + k] = 1; memset(&C->ldt[i + k], 0, sizeof(X86Desc)); }
            return x86_index_sel(i);
        }
        i += k;
    }
    return 0;
}

void sel_free(uint16_t sel, unsigned count) {
    unsigned i = sel >> 3;
    for (unsigned k = 0; k < count && i + k < X86_LDT_SIZE; k++) {
        sel_used[i + k] = 0;
        memset(&C->ldt[i + k], 0, sizeof(X86Desc));
    }
}

void sel_set(uint16_t sel, uint32_t base, uint32_t limit, uint16_t flags) {
    X86Desc *d = &C->ldt[sel >> 3];
    d->base = base; d->limit = limit; d->flags = (uint16_t)(flags | DESC_PRESENT);
}

/* ---------------------------------------------------------------- global heap */
typedef struct { uint32_t lin, size; uint16_t nsel, flags; uint8_t used; } GBlk;
static GBlk g[X86_LDT_SIZE];

static void map_block(uint16_t sel, uint32_t lin, uint32_t size, unsigned nsel, uint16_t dflags) {
    for (unsigned k = 0; k < nsel; k++) {
        uint32_t rest = size - k * 0x10000u;
        uint16_t s = (uint16_t)(sel + 8 * k);
        sel_set(s, lin + k * 0x10000u, k == 0 ? (size ? size - 1 : 0) : (rest > 0x10000 ? 0xFFFF : rest - 1), dflags);
        if (k == 0 && nsel > 1) { C->ldt[s >> 3].flags |= DESC_HUGE_HEAD; C->ldt[s >> 3].count = (uint16_t)nsel; }
    }
}

uint16_t global_alloc(uint16_t flags, uint32_t size) {
    if (size == 0) size = 1;
    unsigned nsel = (size + 0xFFFF) >> 16;
    uint32_t lin = lin_alloc(size);
    if (!lin) return 0;
    uint16_t sel = sel_alloc(nsel);
    if (!sel) { lin_free(lin); return 0; }
    map_block(sel, lin, size, nsel, DESC_DATA);
    GBlk *b = &g[sel >> 3];
    b->lin = lin; b->size = size; b->nsel = (uint16_t)nsel; b->flags = flags; b->used = 1;
    return sel;
}

static GBlk *gb(uint16_t h) {
    unsigned i = (h | 7) >> 3;
    if (i >= X86_LDT_SIZE || !g[i].used) return NULL;
    return &g[i];
}

uint16_t global_realloc(uint16_t h, uint32_t size, uint16_t flags) {
    GBlk *b = gb(h);
    if (!b) return 0;
    (void)flags;
    if (size == 0) size = 1;
    unsigned nsel = (size + 0xFFFF) >> 16;
    uint32_t lin = lin_alloc(size);
    if (!lin) return 0;
    memcpy(C->mem + lin, C->mem + b->lin, b->size < size ? b->size : size);
    lin_free(b->lin);
    uint16_t sel = (uint16_t)(h | 7);
    if (nsel != b->nsel) {
        /* need a different number of selectors: try to grow/shrink in place, else move */
        int ok = 1;
        for (unsigned k = b->nsel; k < nsel; k++) if (sel_used[(sel >> 3) + k]) ok = 0;
        if (ok) {
            for (unsigned k = b->nsel; k < nsel; k++) sel_used[(sel >> 3) + k] = 1;
            for (unsigned k = nsel; k < b->nsel; k++) sel_free((uint16_t)(sel + 8 * k), 1);
        } else {
            uint16_t ns = sel_alloc(nsel);
            if (!ns) { lin_free(lin); return 0; }
            uint16_t fl = b->flags;
            sel_free(sel, b->nsel);
            b->used = 0;
            sel = ns; b = &g[sel >> 3]; b->flags = fl;
        }
    }
    map_block(sel, lin, size, nsel, DESC_DATA);
    b->lin = lin; b->size = size; b->nsel = (uint16_t)nsel; b->used = 1;
    return sel;
}

int global_free(uint16_t h) {
    GBlk *b = gb(h);
    if (!b) return -1;
    lin_free(b->lin);
    sel_free((uint16_t)(h | 7), b->nsel);
    b->used = 0;
    return 0;
}

/* the logical size: a DGROUP has 64 KB of backing but is only as large as its limit says */
uint32_t global_size(uint16_t h) {
    GBlk *b = gb(h);
    if (!b) return 0;
    uint32_t lim = C->ldt[(h | 7) >> 3].limit + 1;
    return lim < b->size ? lim : b->size;
}
uint32_t global_base(uint16_t h) { GBlk *b = gb(h); return b ? b->lin : 0; }

uint16_t global_handle(uint16_t sel) {
    unsigned i = (sel | 7) >> 3;
    if (i < X86_LDT_SIZE && g[i].used) return x86_index_sel(i);
    /* a selector inside a huge block maps to its head */
    for (unsigned k = 1; k < 64 && k <= i; k++)
        if (g[i - k].used && g[i - k].nsel > k) return x86_index_sel(i - k);
    return 0;
}

/* ---------------------------------------------------------------- local heaps */
typedef struct { uint16_t off, size; uint8_t used; } LBlk;
typedef struct { uint16_t sel, start, end; LBlk *b; int n, cap; } LHeap;
static LHeap heaps[64];
static int nheaps;

static LHeap *lheap(uint16_t sel) {
    sel |= 7;
    for (int i = 0; i < nheaps; i++) if (heaps[i].sel == sel) return &heaps[i];
    return NULL;
}

int local_init(uint16_t sel, uint16_t start, uint16_t end) {
    sel |= 7;
    LHeap *h = lheap(sel);
    if (!h) {
        if (nheaps == 64) return 0;
        h = &heaps[nheaps++];
        memset(h, 0, sizeof *h);
        h->sel = sel;
    }
    if (start == 0 && end == 0) return 0;
    if (start == 0) {          /* Windows: start 0 -> heap at the end of the segment, `end` bytes long */
        uint32_t lim = C->ldt[sel >> 3].limit + 1;
        start = (uint16_t)(lim > end ? lim - end : 16);
        end = (uint16_t)(lim - 1);
    }
    start = (uint16_t)((start + 3) & ~3);
    h->start = start; h->end = end;
    h->cap = 64; h->n = 1;
    free(h->b);
    h->b = calloc((size_t)h->cap, sizeof(LBlk));
    h->b[0].off = start; h->b[0].size = (uint16_t)(end - start); h->b[0].used = 0;
    return 1;
}

/* grow the heap at the end of its segment, as Windows grows DGROUP */
static int local_grow(LHeap *h, uint16_t need) {
    uint32_t newend = (uint32_t)h->end + need + 0x400;
    if (newend > 0xFFF0) newend = 0xFFF0;
    if (newend <= h->end) return 0;
    LBlk *last = &h->b[h->n - 1];
    uint16_t add = (uint16_t)(newend - h->end);
    if (!last->used && last->off + last->size == h->end) last->size = (uint16_t)(last->size + add);
    else {
        if (h->n == h->cap) { h->cap *= 2; h->b = realloc(h->b, (size_t)h->cap * sizeof(LBlk)); }
        h->b[h->n].off = h->end; h->b[h->n].size = add; h->b[h->n].used = 0; h->n++;
    }
    h->end = (uint16_t)newend;
    X86Desc *d = &C->ldt[h->sel >> 3];
    if (d->limit < newend) d->limit = newend;
    return 1;
}

uint16_t local_alloc(uint16_t sel, uint16_t flags, uint16_t size) {
    LHeap *h = lheap(sel);
    if (!h || !h->b) return 0;
    size = (uint16_t)((size + 3) & ~3);
    if (!size) size = 4;
    for (int pass = 0; pass < 2; pass++) {
        if (pass && !local_grow(h, size)) break;
        for (int i = 0; i < h->n; i++) {
            LBlk *b = &h->b[i];
            if (b->used || b->size < size) continue;
            if (b->size > size) {
                if (h->n == h->cap) { h->cap *= 2; h->b = realloc(h->b, (size_t)h->cap * sizeof(LBlk)); b = &h->b[i]; }
                memmove(h->b + i + 2, h->b + i + 1, (size_t)(h->n - i - 1) * sizeof(LBlk));
                h->b[i + 1].off = (uint16_t)(b->off + size); h->b[i + 1].size = (uint16_t)(b->size - size); h->b[i + 1].used = 0;
                h->n++;
                b->size = size;
            }
            b->used = 1;
            if (flags & 0x40) memset(C->mem + x86_sel_base(C, sel | 7) + b->off, 0, size);
            return b->off;
        }
    }
    return 0;
}

static int lfind(LHeap *h, uint16_t off) {
    for (int i = 0; i < h->n; i++) if (h->b[i].off == off && h->b[i].used) return i;
    return -1;
}

int local_free(uint16_t sel, uint16_t off) {
    LHeap *h = lheap(sel);
    if (!h) return -1;
    int i = lfind(h, off);
    if (i < 0) return -1;
    h->b[i].used = 0;
    if (i + 1 < h->n && !h->b[i + 1].used) {
        h->b[i].size = (uint16_t)(h->b[i].size + h->b[i + 1].size);
        memmove(h->b + i + 1, h->b + i + 2, (size_t)(h->n - i - 2) * sizeof(LBlk)); h->n--;
    }
    if (i > 0 && !h->b[i - 1].used) {
        h->b[i - 1].size = (uint16_t)(h->b[i - 1].size + h->b[i].size);
        memmove(h->b + i, h->b + i + 1, (size_t)(h->n - i - 1) * sizeof(LBlk)); h->n--;
    }
    return 0;
}

uint16_t local_size(uint16_t sel, uint16_t off) {
    LHeap *h = lheap(sel);
    if (!h) return 0;
    int i = lfind(h, off);
    return i < 0 ? 0 : h->b[i].size;
}

uint16_t local_realloc(uint16_t sel, uint16_t off, uint16_t size, uint16_t flags) {
    LHeap *h = lheap(sel);
    if (!h) return 0;
    int i = lfind(h, off);
    if (i < 0) return 0;
    uint16_t old = h->b[i].size;
    if (((size + 3) & ~3) <= old) return off;
    uint16_t n = local_alloc(sel, flags, size);
    if (!n) return 0;
    uint32_t base = x86_sel_base(C, sel | 7);
    memmove(C->mem + base + n, C->mem + base + off, old);
    local_free(sel, off);
    return n;
}
