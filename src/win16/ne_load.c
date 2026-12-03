/* NE module loader: reads the game's EXE/DLLs from the player's files, gives every segment a
 * selector, applies relocations and links imports (game DLL exports directly, Windows modules
 * through thunks). Mirrors tools/ne/neformat.py. */
#include "win16.h"
#include "u8file.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fixup_prologs(NEMod *m);
static uint16_t U16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t U32(const uint8_t *p) { return U16(p) | ((uint32_t)U16(p + 2) << 16); }

static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return 0;
    return *a == *b;
}

NEMod *win16_find_module(const char *name) {
    for (int i = 0; i < W.nmods; i++) if (ieq(W.mods[i]->name, name)) return W.mods[i];
    return NULL;
}

NEMod *win16_module_by_handle(uint16_t h) {
    h |= 7;
    for (int i = 0; i < W.nmods; i++) {
        NEMod *m = W.mods[i];
        if ((m->hmodule | 7) == h || (m->hinst | 7) == h) return m;
    }
    return NULL;
}

static NEMod *new_module(const char *name) {
    if (W.nmods == W16_MAX_MODS) return NULL;
    NEMod *m = calloc(1, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name);
    for (char *p = m->name; *p; p++) *p = (char)toupper((unsigned char)*p);
    m->index = W.nmods;
    W.mods[W.nmods++] = m;
    m->hmodule = global_alloc(0, 64);
    return m;
}

/* ---------------------------------------------------------------- system modules */
NEMod *win16_system_module(const char *name) {
    NEMod *m = win16_find_module(name);
    if (m) return m;
    const ApiModuleNames *t = NULL;
    for (const ApiModuleNames *a = win16_api_names; a->module; a++) if (ieq(a->module, name)) t = a;
    m = new_module(name);
    if (!m) return NULL;
    m->is_system = 1; m->is_dll = 1;
    m->hinst = m->hmodule;
    m->thunk_sel = sel_alloc(1);
    sel_set(m->thunk_sel, 0, 0xFFFF, DESC_THUNK | DESC_CODE);
    W.c->ldt[m->thunk_sel >> 3].owner = (uint16_t)(m->index + 1);
    int mx = 0;
    if (t) for (const ApiName *n = t->names; n->name; n++) if (n->ordinal > mx) mx = n->ordinal;
    m->max_ord = mx;
    m->handlers = calloc((size_t)mx + 1, sizeof(ApiFn));
    m->api = calloc((size_t)mx + 1, sizeof(ApiName *));
    if (t) for (const ApiName *n = t->names; n->name; n++) m->api[n->ordinal] = n;
    return m;
}

void win16_register(const char *module, const char *name, ApiFn fn) {
    NEMod *m = win16_system_module(module);
    for (int o = 0; o <= m->max_ord; o++)
        if (m->api[o] && ieq(m->api[o]->name, name)) { m->handlers[o] = fn; return; }
    fprintf(stderr, "win16_register: %s.%s not in the API table\n", module, name);
    exit(1);
}

void win16_register_all(const char *module, const ApiReg *regs) {
    for (; regs->name; regs++) win16_register(module, regs->name, regs->fn);
}

static int system_ordinal(NEMod *m, const char *name) {
    for (int o = 0; o <= m->max_ord; o++) if (m->api[o] && ieq(m->api[o]->name, name)) return o;
    return -1;
}

uint16_t win16_thunk_far(const char *module, const char *name, uint16_t *off) {
    NEMod *m = win16_system_module(module);
    int o = system_ordinal(m, name);
    *off = (uint16_t)(o < 0 ? 0 : o);
    return m->thunk_sel;
}

/* ---------------------------------------------------------------- exports */
uint32_t ne_proc_address(NEMod *m, uint16_t ordinal) {
    if (m->is_system) return ordinal <= m->max_ord ? ((uint32_t)m->thunk_sel << 16) | ordinal : 0;
    if (ordinal == 0 || ordinal > m->nent || !m->ent[ordinal].seg) return 0;
    return ((uint32_t)m->seg[m->ent[ordinal].seg].sel << 16) | m->ent[ordinal].off;
}

uint32_t ne_proc_by_name(NEMod *m, const char *name) {
    if (m->is_system) { int o = system_ordinal(m, name); return o < 0 ? 0 : ne_proc_address(m, (uint16_t)o); }
    for (int i = 0; i < m->nnames; i++) if (ieq(m->names[i].name, name)) return ne_proc_address(m, m->names[i].ordinal);
    return 0;
}

/* ---------------------------------------------------------------- loading */
static uint8_t *read_file(const char *name, uint32_t *size) {
    char path[600];
    snprintf(path, sizeof path, "%s/%s", W.game_dir, name);
    FILE *f = u8fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *size = (uint32_t)n;
    return b;
}

static void pstr(const uint8_t *p, char *out, int max) {
    int n = p[0] < max - 1 ? p[0] : max - 1;
    memcpy(out, p + 1, (size_t)n); out[n] = 0;
}

/* value of an imported KERNEL constant, or -1 */
static long kernel_constant(int ordinal) {
    switch (ordinal) {
    case 113: return 3;          /* __AHSHIFT */
    case 114: return 8;          /* __AHINCR */
    case 178: return 0x0429;     /* __WINFLAGS: WF_PMODE | WF_CPU486 | WF_ENHANCED | WF_80x87 */
    }
    return -1;
}

static void patch(NEMod *m, int segn, uint16_t off, int src, uint16_t sel, uint16_t offv, int additive) {
    uint32_t base = m->seg[segn].sel ? x86_sel_base(W.c, m->seg[segn].sel) : 0;
    uint8_t *p = W.c->mem + base + off;
    switch (src) {
    case 0: p[0] = (uint8_t)(additive ? p[0] + offv : offv); break;
    case 2: { uint16_t v = additive ? (uint16_t)(U16(p) + sel) : sel; p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); break; }
    case 3: {
        uint16_t o = additive ? (uint16_t)(U16(p) + offv) : offv;
        p[0] = (uint8_t)o; p[1] = (uint8_t)(o >> 8); p[2] = (uint8_t)sel; p[3] = (uint8_t)(sel >> 8); break;
    }
    case 5: { uint16_t v = additive ? (uint16_t)(U16(p) + offv) : offv; p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); break; }
    default:
        fprintf(stderr, "%s: unsupported relocation source type %d\n", m->name, src);
        exit(1);
    }
}

NEMod *ne_load(const char *fname) {
    char modname[16], file[64];
    snprintf(file, sizeof file, "%s", fname);
    if (!strchr(file, '.')) snprintf(file, sizeof file, "%s.DLL", fname);
    uint32_t size;
    uint8_t *d = read_file(file, &size);
    if (!d) return NULL;
    if (size < 0x40 || d[0] != 'M' || d[1] != 'Z') { free(d); return NULL; }
    uint32_t ne = U32(d + 0x3C);
    if (ne + 0x40 > size || d[ne] != 'N' || d[ne + 1] != 'E') { free(d); return NULL; }
    const uint8_t *h = d + ne;
    pstr(d + ne + U16(h + 0x26), modname, sizeof modname);
    NEMod *m = win16_find_module(modname);
    if (m) { free(d); return m; }
    m = new_module(modname);
    snprintf(m->file, sizeof m->file, "%s", file);
    m->img = d; m->img_size = size;
    m->flags = U16(h + 0x0C);
    m->is_dll = (m->flags & 0x8000) != 0;
    m->autodata = U16(h + 0x0E);
    m->heap = U16(h + 0x10); m->stack = U16(h + 0x12);
    m->entry_ip = U16(h + 0x14); m->entry_cs = U16(h + 0x16);
    m->sp = U16(h + 0x18); m->ss = U16(h + 0x1A);
    m->nseg = U16(h + 0x1C);
    int nmod = U16(h + 0x1E);
    uint32_t segtab = ne + U16(h + 0x22), restab = ne + U16(h + 0x26), modtab = ne + U16(h + 0x28),
             imptab = ne + U16(h + 0x2A), nrtab = U32(h + 0x2C), enttab = ne + U16(h + 0x04);
    uint16_t nrlen = U16(h + 0x20), entlen = U16(h + 0x06);
    int align = U16(h + 0x32) ? U16(h + 0x32) : 9;
    if (m->nseg > NE_MAX_SEGS) { fprintf(stderr, "%s: too many segments\n", file); exit(1); }

    /* imported modules first: game DLLs are loaded (and linked) before this module */
    NEMod *imports[32] = { 0 };
    for (int i = 0; i < nmod && i < 32; i++) {
        char nm[16];
        pstr(d + imptab + U16(d + modtab + 2 * i), nm, sizeof nm);
        NEMod *im = win16_find_module(nm);
        if (!im) im = ne_load(nm);
        if (!im) im = win16_system_module(nm);
        imports[i] = im;
    }

    /* names */
    {
        int cap = 32; m->names = calloc((size_t)cap, sizeof *m->names);
        uint32_t p = restab;
        for (int pass = 0; pass < 2; pass++) {
            uint32_t end = pass ? nrtab + nrlen : size;
            if (pass) p = nrtab;
            if (pass && !nrlen) break;
            int first = 1;
            while (p < end && d[p]) {
                if (m->nnames == cap) { cap *= 2; m->names = realloc(m->names, (size_t)cap * sizeof *m->names); }
                pstr(d + p, m->names[m->nnames].name, 64);
                m->names[m->nnames].ordinal = U16(d + p + 1 + d[p]);
                p += 3u + d[p];
                if (first) { first = 0; continue; }     /* module name / description */
                m->nnames++;
            }
        }
    }
    /* entry table */
    {
        int cap = 64; m->ent = calloc((size_t)cap + 1, sizeof *m->ent);
        uint32_t p = enttab; int ord = 1;
        while (p < enttab + entlen && d[p]) {
            int cnt = d[p], typ = d[p + 1]; p += 2;
            if (typ == 0) { ord += cnt; continue; }
            for (int k = 0; k < cnt; k++, ord++) {
                if (ord >= cap) { cap *= 2; m->ent = realloc(m->ent, ((size_t)cap + 1) * sizeof *m->ent); }
                if (typ == 0xFF) { m->ent[ord].flags = d[p]; m->ent[ord].seg = d[p + 3]; m->ent[ord].off = U16(d + p + 4); p += 6; }
                else { m->ent[ord].flags = d[p]; m->ent[ord].seg = (uint8_t)typ; m->ent[ord].off = U16(d + p + 1); p += 3; }
            }
        }
        m->nent = (uint16_t)(ord - 1);
        for (int k = ord; k <= cap; k++) m->ent[k].seg = 0;
    }

    /* segments */
    for (int i = 1; i <= m->nseg; i++) {
        const uint8_t *s = d + segtab + 8 * (i - 1);
        uint32_t foff = (uint32_t)U16(s) << align, flen = U16(s + 2), fl = U16(s + 4), minalloc = U16(s + 6);
        if (U16(s) && !flen) flen = 0x10000;
        uint32_t alloc = minalloc ? minalloc : 0x10000;
        if (flen > alloc) alloc = flen;
        if (i == m->autodata) {
            alloc += m->heap + (m->is_dll ? 0 : m->stack);
            if (alloc > 0x10000) alloc = 0x10000;
        }
        /* DGROUP gets 64 KB of backing so the local heap can grow (LocalAlloc raises the limit) */
        uint16_t sel = global_alloc(0, i == m->autodata ? 0x10000 : alloc);
        if (!sel) { fprintf(stderr, "%s: out of memory loading segment %d\n", file, i); exit(1); }
        if (i == m->autodata) W.c->ldt[sel >> 3].limit = alloc - 1;
        X86Desc *ds = &W.c->ldt[sel >> 3];
        ds->flags = (uint16_t)((ds->flags & ~DESC_DATA) | ((fl & 1) ? DESC_DATA : DESC_CODE));
        ds->owner = (uint16_t)(m->index + 1); ds->segnum = (uint16_t)i;
        if (U16(s)) memcpy(W.c->mem + ds->base, d + foff, flen);
        m->seg[i].sel = sel; m->seg[i].size = alloc; m->seg[i].nflags = (uint16_t)fl;
        m->seg[i].minalloc = minalloc ? minalloc : 0x10000;
    }
    m->hinst = m->autodata ? m->seg[m->autodata].sel : m->hmodule;

    /* relocations */
    for (int i = 1; i <= m->nseg; i++) {
        const uint8_t *s = d + segtab + 8 * (i - 1);
        uint32_t foff = (uint32_t)U16(s) << align, flen = U16(s + 2), fl = U16(s + 4);
        if (U16(s) && !flen) flen = 0x10000;
        if (!(fl & 0x100) || !U16(s)) continue;
        uint32_t q = foff + flen;
        int nrel = U16(d + q); q += 2;
        uint8_t *segmem = W.c->mem + x86_sel_base(W.c, m->seg[i].sel);
        for (int k = 0; k < nrel; k++, q += 8) {
            int src = d[q], rf = d[q + 1];
            uint16_t off = U16(d + q + 2), a = U16(d + q + 4), b = U16(d + q + 6);
            int kind = rf & 3, additive = (rf & 4) != 0;
            uint16_t tsel = 0, toff = 0;
            int constant = 0;
            if (kind == 0) {
                int sn = a & 0xFF;
                if (sn == 0xFF) { sn = m->ent[b].seg; b = m->ent[b].off; }
                tsel = m->seg[sn].sel; toff = b;
            } else if (kind == 1 || kind == 2) {
                NEMod *im = imports[a - 1];
                uint32_t fp;
                if (kind == 1) {
                    long kc = (im->is_system && ieq(im->name, "KERNEL")) ? kernel_constant(b) : -1;
                    if (kc >= 0) { constant = 1; toff = (uint16_t)kc; tsel = (uint16_t)kc; fp = 1; }
                    else fp = ne_proc_address(im, b);
                } else {
                    char nm[64]; pstr(d + imptab + b, nm, sizeof nm);
                    fp = ne_proc_by_name(im, nm);
                }
                if (!fp) { fprintf(stderr, "%s: unresolved import %s.%u\n", m->name, im->name, b); exit(1); }
                if (!constant) { tsel = (uint16_t)(fp >> 16); toff = (uint16_t)fp; }
            } else {
                continue;   /* OSFIXUP: floating point instructions run on the real FPU */
            }
            /* walk the chain (non-additive): each site holds the offset of the next one */
            uint16_t o = off;
            for (int guard = 0; guard < 4096; guard++) {
                uint16_t next = (uint16_t)(segmem[o] | (segmem[(uint16_t)(o + 1)] << 8));
                patch(m, i, o, src, tsel, toff, additive);
                if (additive || src == 0 || next == 0xFFFF || next >= m->seg[i].size) break;
                o = next;
            }
        }
    }
    fixup_prologs(m);
    if (getenv("HIPPO_LOADTRACE")) {
        fprintf(stderr, "loaded %s (%s): %d segments, hinst %04X\n", m->name, file, m->nseg, m->hinst);
        for (int i = 1; i <= m->nseg; i++)
            fprintf(stderr, "  seg%d sel %04X size %05X %s\n", i, m->seg[i].sel, m->seg[i].size, (m->seg[i].nflags & 1) ? "DATA" : "CODE");
    }
    return m;
}

/* Exported far functions start with PUSH DS; POP AX; NOP (or MOV AX,DS; NOP). Windows rewrites
 * them: in a DLL (single data) to MOV AX,<DGROUP> when the entry uses the shared data segment, in
 * an EXE (multiple data) to three NOPs, so the caller (USER, a MakeProcInstance thunk) supplies
 * AX. Same rules as Wine's NE_FixupPrologs. */
static void fixup_prologs(NEMod *m) {
    if (!m->autodata) return;
    uint16_t dgroup = m->seg[m->autodata].sel;
    int single = (m->flags & 1) != 0, multiple = (m->flags & 2) != 0;
    for (int o = 1; o <= m->nent; o++) {
        int sn = m->ent[o].seg;
        if (!sn || sn > m->nseg || (m->seg[sn].nflags & 1)) continue;
        uint8_t *p = W.c->mem + x86_sel_base(W.c, m->seg[sn].sel) + m->ent[o].off;
        if (!((p[0] == 0x1E && p[1] == 0x58) || (p[0] == 0x8C && p[1] == 0xD8)) || p[2] != 0x90) continue;
        if (m->ent[o].flags & 2) {
            if (single) { p[0] = 0xB8; p[1] = (uint8_t)dgroup; p[2] = (uint8_t)(dgroup >> 8); }
        } else if (multiple) {
            p[0] = p[1] = p[2] = 0x90;
        }
    }
}

uint16_t win16_dgroup_of(uint16_t code_sel) {
    X86Desc *d = &W.c->ldt[code_sel >> 3];
    if (!d->owner) return W.exe ? W.exe->hinst : 0;
    NEMod *m = W.mods[d->owner - 1];
    return m->autodata ? m->seg[m->autodata].sel : m->hinst;
}

/* ---------------------------------------------------------------- start-up */
int ne_init_dlls(void) {
    X86 *c = W.c;
    /* the loader's own stack for LibEntry calls */
    if (!W.init_stack_sel) W.init_stack_sel = global_alloc(0, 0x4000);
    for (int i = 0; i < W.nmods; i++) {
        NEMod *m = W.mods[i];
        if (m->is_system || !m->is_dll || !m->entry_cs) continue;
        x86_load_seg(c, X86_SS, W.init_stack_sel);
        SP_ = 0x3FF0;
        x86_load_seg(c, X86_DS, m->hinst);
        x86_load_seg(c, X86_ES, 0);
        DI_ = m->hinst; CX_ = m->heap; SI_ = 0;
        x86_call_far(c, m->seg[m->entry_cs].sel, m->entry_ip);
        if (W.trace_api) fprintf(stderr, "LibEntry %s -> %04X\n", m->name, AX_);
        if (!AX_) { fprintf(stderr, "%s: LibEntry failed\n", m->name); return -1; }
    }
    return 0;
}

void ne_start_exe(NEMod *m, const char *cmdline) {
    X86 *c = W.c;
    W.exe = m;
    /* PSP with the command line at 80h */
    W.psp_sel = global_alloc(0, 0x100);
    uint8_t *psp = c->mem + x86_sel_base(c, W.psp_sel);
    psp[0] = 0xCD; psp[1] = 0x20;
    size_t n = strlen(cmdline); if (n > 126) n = 126;
    /* Windows NUL-terminates the command tail (WinMain's lpCmdLine points at it) */
    psp[0x80] = (uint8_t)n; memcpy(psp + 0x81, cmdline, n); psp[0x81 + n] = 0; psp[0x82 + n] = 0x0D;
    uint16_t dgroup = m->seg[m->autodata].sel;
    x86_load_seg(c, X86_DS, dgroup);
    x86_load_seg(c, X86_SS, m->ss ? m->seg[m->ss].sel : dgroup);
    /* Windows places the stack right after the static data of DGROUP and the local heap after it */
    uint32_t top = m->seg[m->ss ? m->ss : m->autodata].minalloc + m->stack;
    x86_load_seg(c, X86_ES, W.psp_sel);
    for (int i = 0; i < 8; i++) c->r[i].e = 0;
    SP_ = (uint16_t)(m->sp ? m->sp : (top >= 0x10000 ? 0xFFFE : (top & ~1u)));
    AX_ = 0; BX_ = m->stack; CX_ = m->heap; DI_ = m->hinst; SI_ = 0; BP_ = 0;
    x86_far_jump(c, m->seg[m->entry_cs].sel, m->entry_ip);
}

/* ---------------------------------------------------------------- resources */
/* Find a resource in a module's NE resource table. type/id: integer (with the high bit set as
 * stored in the file) or a name. Returns a pointer into the file image and its size. */
const uint8_t *ne_resource(NEMod *m, uint16_t type, const char *type_name, uint16_t id, const char *name, uint32_t *size) {
    if (!m || !m->img) return NULL;
    const uint8_t *d = m->img;
    uint32_t ne = U32(d + 0x3C);
    uint16_t rt = U16(d + ne + 0x24), rn = U16(d + ne + 0x26);
    if (rt == rn) return NULL;
    uint32_t p = ne + rt;
    int shift = U16(d + p); p += 2;
    while (p + 8 <= m->img_size) {
        uint16_t tid = U16(d + p), cnt = U16(d + p + 2);
        if (!tid) break;
        int tmatch;
        if (tid & 0x8000) tmatch = !type_name && (tid & 0x7FFF) == type;
        else {
            char nm[64]; pstr(d + ne + rt + tid, nm, sizeof nm);
            tmatch = type_name && ieq(nm, type_name);
        }
        p += 8;
        for (int i = 0; i < cnt; i++, p += 12) {
            if (!tmatch) continue;
            uint16_t off = U16(d + p), len = U16(d + p + 2), rid = U16(d + p + 6);
            int match;
            if (rid & 0x8000) match = !name && (rid & 0x7FFF) == id;
            else { char nm[64]; pstr(d + ne + rt + rid, nm, sizeof nm); match = name && ieq(nm, name); }
            if (match) {
                uint32_t fo = (uint32_t)off << shift;
                if (size) *size = (uint32_t)len << shift;
                return fo < m->img_size ? d + fo : NULL;
            }
        }
    }
    return NULL;
}
