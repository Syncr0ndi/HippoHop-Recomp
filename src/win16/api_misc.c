/* WIN87EM, TOOLHELP and SHELL. */
#include "win16.h"
#include <string.h>

#define C (a->c)

/* __fpMath: register-based FPU emulator entry; BX = function. The FPU is real, so every
 * function succeeds. */
static void fpMath(ApiCall *a) {
    X86 *c = C;
    switch (BX_) {
    case 0: x87_init(c); AX_ = 0; break;      /* initialise */
    case 1: break;                            /* terminate */
    case 2: break;                            /* set error handler (ES:DI?) */
    case 3: AX_ = 0; break;                   /* clear exceptions */
    case 4: AX_ = c->fsw; break;              /* status */
    case 5: AX_ = c->fcw; c->fcw = c->fcw; break;
    case 6: AX_ = 1; break;                   /* coprocessor present */
    default: AX_ = 0; break;
    }
}

/* MemManInfo(LPMEMMANINFO) -> fills dwSize-prefixed structure */
static void MemManInfo(ApiCall *a) {
    uint8_t *p = arg_p(a);
    if (!p) { ret_w(a, 0); return; }
    uint32_t fr = mem_free_bytes(), pg = fr / 4096;
    uint32_t vals[] = { 0, fr, pg, pg, (X86_MEM_SIZE / 4096), pg, (X86_MEM_SIZE / 4096), 0, 0, 0 };
    /* dwSize, dwLargestFreeBlock, dwMaxPagesAvailable, dwMaxPagesLockable, dwTotalLinearSpace,
       dwTotalUnlockedPages, dwFreePages, dwTotalPages, dwFreeLinearSpace, dwSwapFilePages; wPageSize */
    uint32_t size; memcpy(&size, p, 4);
    for (int i = 1; i < 10 && 4 * (i + 1) <= (int)size; i++) memcpy(p + 4 * i, &vals[i], 4);
    if (size >= 42) { uint16_t ps = 4096; memcpy(p + 40, &ps, 2); }
    ret_w(a, 1);
}

static void ShellExecute(ApiCall *a) {
    arg_w(a); arg_l(a); arg_l(a); arg_l(a); arg_l(a); arg_w(a);
    ret_w(a, 2);         /* not supported: file not found */
}
static void ExtractIcon(ApiCall *a) { arg_w(a); arg_l(a); arg_w(a); ret_w(a, 0); }

void api_misc_register(void) {
    win16_register("WIN87EM", "__fpMath", fpMath);
    win16_register("TOOLHELP", "MemManInfo", MemManInfo);
    win16_register("SHELL", "ShellExecute", ShellExecute);
    win16_register("SHELL", "ExtractIcon", ExtractIcon);
}
