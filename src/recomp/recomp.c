/* Recompile the loaded game modules to C and compile it in memory with libtcc (TinyCC). */
#include "recomp.h"
#include "hippo_map.h"
#include "libtcc.h"
#include "win16.h"
#include "x86gen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void x86_lseg(X86 *c, int s, uint16_t sel);
int x86_far_xfer(X86 *c, uint16_t sel, uint16_t ip);
void x86_run_until(X86 *c, uint16_t cs, uint16_t ip, uint16_t sp_min);
void x86_enter_other(X86 *c, x86_fn self);

/* every runtime function the generated code may call (it imports no data) */
#define SYM(x) { #x, (void *)&x }
static const struct { const char *name; void *addr; } runtime_symbols[] = {
    SYM(x86_alu8), SYM(x86_alu16), SYM(x86_alu32),
    SYM(x86_shift8), SYM(x86_shift16), SYM(x86_shift32), SYM(x86_shld16), SYM(x86_shld32),
    SYM(x86_mul8), SYM(x86_imul8), SYM(x86_mul16), SYM(x86_imul16), SYM(x86_mul32), SYM(x86_imul32),
    SYM(x86_imul16x), SYM(x86_imul32x),
    SYM(x86_div8), SYM(x86_idiv8), SYM(x86_div16), SYM(x86_idiv16), SYM(x86_div32), SYM(x86_idiv32),
    SYM(x86_daa), SYM(x86_das), SYM(x86_aaa), SYM(x86_aas), SYM(x86_aam), SYM(x86_aad),
    SYM(x86_movs), SYM(x86_cmps), SYM(x86_stos), SYM(x86_lods), SYM(x86_scas), SYM(x86_enter),
    SYM(x87_exec), SYM(x86_step), SYM(x86_lseg), SYM(x86_far_xfer), SYM(x86_run_until),
    SYM(x86_enter_other), SYM(x86_interpret), SYM(x86_far_jump), SYM(x86_fatal), SYM(x86_seg_fault),
    SYM(x86_watch_check), SYM(x86_note_transfer),
};

static char *err_out; static size_t err_cap;
static void on_error(void *opaque, const char *msg) {
    (void)opaque;
    if (err_out && err_cap) { size_t n = strlen(err_out); snprintf(err_out + n, err_cap - n, "%s\n", msg); }
}

/* HIPPO_SEED_LOG=file (with HIPPO_INTERP_PROFILE): append every address where the interpreter
 * was entered as a mapper seed "MODULE SEG OFFSET" (addresses only); then print the profile */
void recomp_report(X86 *c) {
    if (getenv("HIPPO_SEED_LOG")) {
        FILE *f = fopen(getenv("HIPPO_SEED_LOG"), "a");
        uint32_t at; uint64_t n;
        for (int i = 0; f && i < 4096; i++) {
            if (!x86_interp_profile_entry(i, &at, &n)) continue;
            X86Desc *d = &c->ldt[(at >> 16) >> 3];
            if (!d->owner || !d->segnum) continue;
            for (int k = 0; k < W.nmods; k++)
                if (W.mods[k]->index + 1 == d->owner)
                    fprintf(f, "%s %u %04x   # run time: %llu instructions\n", W.mods[k]->name, d->segnum, at & 0xFFFF, (unsigned long long)n);
        }
        if (f) fclose(f);
    }
    x86_interp_profile_dump();
}

int recomp_prepare(X86 *c, char *err, size_t errlen) {
    if (err && errlen) err[0] = 0;
    if (getenv("HIPPO_INTERP")) return 1;
    clock_t t0 = clock();
    GenSeg segs[64]; int n = 0;
    for (int i = 0; i < hippo_map_count && n < 64; i++) {
        NEMod *m = win16_find_module(hippo_map[i].module);
        if (!m || hippo_map[i].seg > m->nseg) continue;
        uint16_t sel = m->seg[hippo_map[i].seg].sel;
        if (!sel) continue;
        segs[n].sel = sel; segs[n].map = &hippo_map[i]; n++;
    }
    if (!n) { snprintf(err, errlen, "no game code segments found"); return 0; }
    static GenStats st;
    size_t len;
    char *src = x86gen_build(c, segs, n, &st, &len);
    clock_t t1 = clock();
    const char *dump = getenv("HIPPO_GEN_DUMP");
    if (dump) { FILE *f = fopen(dump, "wb"); if (f) { fwrite(src, 1, len, f); fclose(f); } }

    err_out = err; err_cap = errlen;
    TCCState *s = tcc_new();
    if (!s) { snprintf(err, errlen, "can't start the C compiler"); free(src); return 0; }
    tcc_set_error_func(s, NULL, on_error);
    tcc_set_options(s, "-nostdlib -nostdinc");
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    for (size_t i = 0; i < sizeof runtime_symbols / sizeof *runtime_symbols; i++)
        tcc_add_symbol(s, runtime_symbols[i].name, runtime_symbols[i].addr);
    if (tcc_compile_string(s, src) < 0 || tcc_relocate(s) < 0) { tcc_delete(s); free(src); return 0; }
    free(src);
    const X86GenEntry *entries = (const X86GenEntry *)tcc_get_symbol(s, "x86gen_entries");
    const unsigned *count = (const unsigned *)tcc_get_symbol(s, "x86gen_entry_count");
    if (!entries || !count) { snprintf(err, errlen, "compiled code has no entry table"); tcc_delete(s); return 0; }
    x86gen_install(c, entries, *count);
    /* the TCCState owns the code memory: keep it for the life of the process */
    clock_t t2 = clock();
    if (getenv("HIPPO_GEN_STATS")) {
        fprintf(stderr, "[recomp] %d segments, %d functions, %d labels, %d instructions (%d run by the interpreter one at a time, "
                        "%d map starts inside loaded instructions), %zu KB of C, generate %.0f ms, compile %.0f ms\n",
                n, st.functions, st.labels, st.insns, st.delegated, st.skipped, len / 1024,
                (t1 - t0) * 1000.0 / CLOCKS_PER_SEC, (t2 - t1) * 1000.0 / CLOCKS_PER_SEC);
        for (int k = 0; k < 512; k++)
            if (st.delegated_ops[k]) fprintf(stderr, "[recomp]   delegated %s%02X: %d\n", k >= 0x100 ? "0F " : "", k & 0xFF, st.delegated_ops[k]);
    }
    return 1;
}
