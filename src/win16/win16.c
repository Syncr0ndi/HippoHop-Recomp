/* Win16 core: start-up, API thunk dispatch, software interrupts, path mapping. */
#include "win16.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Win16 W;

void *arg_p(ApiCall *a) {
    uint32_t fp = arg_l(a);
    if (!fp) return NULL;
    return x86_farptr(a->c, fp);
}

void win16_dos(X86 *c);      /* dos.c */
void win16_dpmi(X86 *c);     /* dos.c */

static void return_thunk(X86 *c) { (void)c; }
static void win16_sync(X86 *c) { (void)c; mm_poll(); }

void win16_init(X86 *c, const char *game_dir) {
    memset(&W, 0, sizeof W);
    W.c = c;
    snprintf(W.game_dir, sizeof W.game_dir, "%s", game_dir);
    W.dos_dir = "C:\\HIPPOHOP";
    W.trace_api = getenv("HIPPO_APITRACE") != NULL;
    mem_init(c);
    /* host return address selector (see x86_call_far) */
    x86_return_sel = sel_alloc(1);
    sel_set(x86_return_sel, 0, 0xFFFF, DESC_THUNK | DESC_CODE);
    (void)return_thunk;
    c->thunk = win16_thunk;
    c->sync = win16_sync;
    c->int_handler = win16_int;
    api_kernel_register();
    api_user_register();
    api_gdi_register();
    api_mmsystem_register();
    api_misc_register();
}

static void trace_call(X86 *c, NEMod *m, int ord, const ApiName *n) {
    uint16_t sp = SP_;
    uint16_t rip = rd16(c, X86_SS, sp), rcs = rd16(c, X86_SS, (uint16_t)(sp + 2));
    fprintf(stderr, "[api] %04X:%04X %s.%s(", rcs, rip, m->name, n ? n->name : "?");
    if (n && n->argbytes > 0) {
        uint32_t pos = (uint16_t)(sp + 4 + n->argbytes);
        const char *a = n->args;
        int first = 1;
        while (*a && *a != '-') {
            while (*a == ' ') a++;
            char t[16]; int k = 0;
            while (*a && *a != ' ' && k < 15) t[k++] = *a++;
            t[k] = 0;
            if (!k) break;
            if (!first) fputs(", ", stderr);
            first = 0;
            if (!strcmp(t, "word") || !strcmp(t, "s_word")) { pos -= 2; fprintf(stderr, "%04X", rd16(c, X86_SS, pos & 0xFFFF)); }
            else {
                pos -= 4;
                uint32_t v = rd32(c, X86_SS, pos & 0xFFFF);
                if ((!strcmp(t, "str") || !strcmp(t, "segstr")) && v) {
                    const char *s = x86_farptr(c, v);
                    if ((v >> 16) == 0) fprintf(stderr, "#%u", v);
                    else fprintf(stderr, "\"%.60s\"", s);
                } else fprintf(stderr, "%04X:%04X", v >> 16, v & 0xFFFF);
            }
        }
    }
    fputs(")", stderr);
}

void win16_thunk(X86 *c) {
    uint16_t sel = c->sreg[X86_CS];
    X86Desc *d = &c->ldt[sel >> 3];
    if (!d->owner) x86_fatal(c, "call into unknown thunk selector %04X:%04X", sel, c->ip);
    NEMod *m = W.mods[d->owner - 1];
    int ord = c->ip;
    const ApiName *n = ord <= m->max_ord ? m->api[ord] : NULL;
    ApiFn fn = ord <= m->max_ord ? m->handlers[ord] : NULL;
    if (W.trace_api) trace_call(c, m, ord, n);
    {   /* HIPPO_BREAK=<api name>: dump registers and the BP call chain when it is called */
        static const char *brk; static int brk_init;
        if (!brk_init) { brk = getenv("HIPPO_BREAK"); brk_init = 1; }
        if (brk && n && !_stricmp(brk, n->name)) {
            char buf[4096];
            x86_trace_dump(c, buf, sizeof buf);
            fprintf(stderr, "\n[break] %s\n%s", n->name, buf);
            uint16_t bp = BP_;
            fprintf(stderr, "[break] caller %04X:%04X; BP chain:", rd16(c, X86_SS, (uint16_t)(SP_ + 2)), rd16(c, X86_SS, SP_));
            for (int k = 0; k < 16 && bp; k++) {
                uint16_t ip = rd16(c, X86_SS, (uint16_t)((bp & ~1) + 2)), cs = (bp & 1) ? rd16(c, X86_SS, (uint16_t)((bp & ~1) + 4)) : 0;
                fprintf(stderr, " %04X:%04X", cs, ip);
                bp = rd16(c, X86_SS, (uint16_t)(bp & ~1));
            }
            fputs("\n", stderr);
        }
    }
    if (!fn) {
        if (W.trace_api) fputs("\n", stderr);
        uint16_t sp = SP_;
        x86_load_seg(c, X86_CS, rd16(c, X86_SS, (uint16_t)(sp + 2)));
        c->ip = rd16(c, X86_SS, sp);
        x86_fatal(c, "unimplemented Windows function %s.%s (ordinal %d, %d argument bytes), called from %04X:%04X",
                  m->name, n ? n->name : "?", ord, n ? n->argbytes : -1, c->sreg[X86_CS], c->ip);
    }
    ApiCall a;
    a.c = c;
    a.argbytes = n && n->argbytes > 0 ? n->argbytes : 0;
    a.pos = (uint16_t)(SP_ + 4 + a.argbytes);
    a.no_ret = 0;
    a.cdecl_ = n && n->argbytes == -2;
    if (a.cdecl_) a.pos = (uint16_t)(SP_ + 4);
    a.name = n ? n->name : "?";
    fn(&a);
    if (W.trace_api) fprintf(stderr, " = %04X:%04X\n", DX_, AX_);
    /* a call may have moved memory (GlobalReAlloc, local heap growth): refresh the cached segment
     * bases, as returning from KERNEL to the program does on Windows */
    for (int s = 0; s < 6; s++) if (s != X86_CS) c->sbase[s] = c->ldt[c->sreg[s] >> 3].base;
    if (!a.no_ret) x86_retf(c, (unsigned)a.argbytes);
}

uint32_t win16_callback(uint32_t fp, const uint16_t *args, int nwords) {
    X86 *c = W.c;
    X86Reg r[8]; memcpy(r, c->r, sizeof r);
    uint16_t sr[6]; memcpy(sr, c->sreg, sizeof sr);
    uint32_t fl = x86_get_flags(c);
    for (int i = 0; i < nwords; i++) push16(c, args[i]);
    uint16_t sel = (uint16_t)(fp >> 16);
    uint16_t dg = win16_dgroup_of(sel);
    AX_ = dg;                               /* exported EXE functions expect DS in AX */
    x86_load_seg(c, X86_DS, dg);
    x86_call_far(c, sel, (uint16_t)fp);
    uint32_t ret = ((uint32_t)DX_ << 16) | AX_;
    uint16_t sp = SP_;
    memcpy(c->r, r, sizeof r);
    SP_ = sp;                               /* the callee popped its arguments (Pascal) */
    if (SP_ != r[X86_SP].w) x86_fatal(c, "callback %04X:%04X left the stack unbalanced", sel, (uint16_t)fp);
    for (int i = 0; i < 6; i++) if (i != X86_CS) x86_load_seg(c, i, sr[i]);
    x86_set_flags(c, fl);
    return ret;
}

void win16_int(X86 *c, int vec) {
    switch (vec) {
    case 0x21: win16_dos(c); return;
    case 0x31: win16_dpmi(c); return;
    case 0x2F: return;                  /* multiplex: nothing installed */
    case 0x03: return;                  /* breakpoint */
    case 0x1A: DX_ = 0; CX_ = 0; return; /* BIOS time */
    }
    x86_fatal(c, "unhandled software interrupt %02X (AX=%04X)", vec, AX_);
}

/* "C:\HIPPOHOP\FILE.BIN", "D:\HIPPOHOP\x", "\HIPPOHOP\x", "FILE.BIN" -> <game_dir>/... ;
 * "C:\WINDOWS\x" -> <game_dir>/windows/x (the game's own settings) */
int win16_host_path(const char *dos, char *out, size_t size) {
    char t[300];
    size_t k = 0;
    const char *p = dos;
    if (isalpha((unsigned char)p[0]) && p[1] == ':') p += 2;
    while (*p == '\\' || *p == '/') p++;
    for (; *p && k < sizeof t - 1; p++) t[k++] = (char)(*p == '\\' ? '/' : toupper((unsigned char)*p));
    t[k] = 0;
    const char *rest = t;
    const char *sub = "";
    if (!strncmp(t, "HIPPOHOP/", 9)) rest = t + 9;
    else if (!strncmp(t, "WINDOWS/SYSTEM/", 15)) { rest = t + 15; sub = "windows/"; }
    else if (!strncmp(t, "WINDOWS/", 8)) { rest = t + 8; sub = "windows/"; }
    else if (!strcmp(t, "WINDOWS")) { rest = ""; sub = "windows"; }
    if (strstr(rest, "..")) return -1;
    int n = snprintf(out, size, "%s/%s%s", W.game_dir, sub, rest);
    return n < 0 || (size_t)n >= size ? -1 : 0;
}
