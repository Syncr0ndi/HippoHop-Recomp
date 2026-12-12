/* Recompile the loaded game modules to C and compile that in memory (TinyCC). Call after the
 * modules are loaded (ne_load) and before any of their code runs (ne_init_dlls).
 * Environment: HIPPO_INTERP=1 skips it (interpreter only); HIPPO_GEN_DUMP=file saves the C. */
#pragma once
#include "x86.h"
#include <stddef.h>

/* returns 1 when recompiled code is installed (or skipped on request), 0 on error (err filled) */
int recomp_prepare(X86 *c, char *err, size_t errlen);
/* at exit: HIPPO_SEED_LOG / HIPPO_INTERP_PROFILE reports */
void recomp_report(X86 *c);
