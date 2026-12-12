/* Run-time x86 -> C code generator for the game's 16-bit code.
 *
 * Works on the code as loaded (relocations applied, prologues fixed up), guided by the shipped code
 * map (hippo_map.c: instruction starts and entry labels). Each code segment is split into C
 * functions at the map's function starts; each function begins with switch (c->ip) over its
 * labels, so the dispatcher can enter it at any entry. Instructions become C statements that use
 * the same helpers as the interpreter (x86.h), so both define the same behaviour. */
#pragma once
#include "x86.h"
#include "hippo_map.h"
#include <stddef.h>

typedef struct {
    uint16_t sel;                 /* selector the segment is loaded at */
    const HippoSegMap *map;
} GenSeg;

typedef struct {
    int functions, labels, insns;
    int delegated;                /* instructions handed to the interpreter one at a time (x86_step) */
    int skipped;                  /* map starts inside an instruction of the loaded code */
    int delegated_ops[512];       /* per opcode (0x100 + second byte for 0F xx) */
} GenStats;

/* Builds the C source (malloc'd, NUL-terminated). It defines
 *   const X86GenEntry x86gen_entries[]; const unsigned x86gen_entry_count; */
char *x86gen_build(X86 *c, const GenSeg *segs, int nsegs, GenStats *st, size_t *len);

typedef struct { uint16_t sel, ip; x86_fn fn; } X86GenEntry;
/* fills c->code_tab from an entry table */
void x86gen_install(X86 *c, const X86GenEntry *e, unsigned n);

extern const char x86_header_text[];     /* src/runtime/x86.h, embedded at build time */
