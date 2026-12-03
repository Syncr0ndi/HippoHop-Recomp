/* KERNEL: memory, modules, tasks, strings, profile (.ini) files, files. */
#include "win16.h"
#include "u8file.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void host_full_path(const char *in, char *out, size_t n);
unsigned host_ini_int(const char *app, const char *key, int def, const char *file);
unsigned host_ini_str(const char *app, const char *key, const char *def, char *buf, unsigned n, const char *file);
int host_ini_write(const char *app, const char *key, const char *val, const char *file);

#define C (a->c)

int dos_file_open(const char *path, int mode, int create);   /* dos.c */
void dos_file_close(int h);
void win16_dos(X86 *c);

static uint32_t farret(uint16_t sel, uint16_t off) { return ((uint32_t)sel << 16) | off; }
static uint32_t ptr_of(X86 *c, const void *host) { (void)c; (void)host; return 0; }

/* ---------------------------------------------------------------- task start-up */
static void InitTask(ApiCall *a) {
    X86 *c = C;
    NEMod *m = W.exe;
    uint16_t ds = c->sreg[X86_DS];
    uint32_t base = x86_sel_base(c, ds);
    uint16_t sp_top = (uint16_t)(SP_ + 4);             /* caller's SP after our RETF */
    /* instance data: stack bounds used by the C runtime's stack checks */
    lwr16(c, base + 0x0A, (uint16_t)(sp_top - m->stack + 0x100));   /* pStackTop (lowest usable) */
    lwr16(c, base + 0x0C, sp_top);                                    /* pStackMin */
    lwr16(c, base + 0x0E, sp_top);                                    /* pStackBot */
    if (m->heap) local_init(ds, 0, m->heap);
    AX_ = 1;
    BX_ = 0x81;                 /* command line offset in the PSP */
    CX_ = m->stack;
    DX_ = 1;                    /* nCmdShow = SW_SHOWNORMAL */
    SI_ = 0;                    /* hPrevInstance */
    DI_ = m->hinst;
    x86_load_seg(c, X86_ES, W.psp_sel);
}
static void WaitEvent(ApiCall *a) { arg_w(a); ret_w(a, 0); }
static void GetVersion(ApiCall *a) { ret_l(a, 0x05000A03); }          /* Windows 3.10 on DOS 5.0 */
static void GetWinFlags(ApiCall *a) { ret_l(a, 0x0429); }
static void GetCurrentTask(ApiCall *a) { ret_l(a, W.psp_sel); }
static void SetErrorMode(ApiCall *a) { arg_w(a); ret_w(a, 0); }
static void IsDBCSLeadByte(ApiCall *a) { arg_w(a); ret_w(a, 0); }
static void GetModuleUsage(ApiCall *a) { arg_w(a); ret_w(a, 1); }
static void DOS3Call(ApiCall *a) { win16_dos(C); }

static void FatalExit(ApiCall *a) { int code = arg_sw(a); x86_fatal(C, "FatalExit(%d)", code); }
static void FatalAppExit(ApiCall *a) {
    arg_w(a);
    const char *msg = arg_p(a);
    x86_fatal(C, "FatalAppExit: %s", msg ? msg : "");
}

static void GetDOSEnvironment(ApiCall *a) {
    if (!W.env_sel) {
        static const char env[] = "PATH=C:\\WINDOWS;C:\\HIPPOHOP\0TEMP=C:\\WINDOWS\0\0";
        W.env_sel = global_alloc(0, sizeof env + 16);
        memcpy(C->mem + global_base(W.env_sel), env, sizeof env);
    }
    ret_l(a, farret(W.env_sel, 0));
}

/* ---------------------------------------------------------------- global memory */
static void GlobalAlloc(ApiCall *a) {
    uint16_t fl = arg_w(a); uint32_t sz = arg_l(a);
    ret_w(a, global_alloc(fl, sz));
}
static void GlobalReAlloc(ApiCall *a) {
    uint16_t h = arg_w(a); uint32_t sz = arg_l(a); uint16_t fl = arg_w(a);
    if (fl & 0x80) { ret_w(a, h); return; }       /* GMEM_MODIFY: only flags */
    ret_w(a, global_realloc(h, sz, fl));
}
static void GlobalFree(ApiCall *a) { uint16_t h = arg_w(a); ret_w(a, global_free(h) ? h : 0); }
static void GlobalLock(ApiCall *a) {
    uint16_t h = arg_w(a);
    ret_l(a, global_size(h) ? farret((uint16_t)(h | 7), 0) : 0);
}
static void GlobalSize(ApiCall *a) { uint16_t h = arg_w(a); ret_l(a, global_size(h)); }
static void GlobalHandle(ApiCall *a) {
    uint16_t s = arg_w(a);
    uint16_t h = global_handle(s);
    ret_l(a, h ? farret((uint16_t)(s | 7), h) : 0);
}
static void GlobalCompact(ApiCall *a) { arg_l(a); ret_l(a, mem_free_bytes()); }
static void GetFreeSpace(ApiCall *a) { arg_w(a); ret_l(a, mem_free_bytes()); }
/* conventional memory (below 1 MB): Windows 3.1 typically had about 400 KB of it free */
#define DOS_POOL (400u * 1024)
static uint32_t dos_used;
static void GlobalDOSAlloc(ApiCall *a) {
    uint32_t sz = arg_l(a);
    if (!sz || dos_used + sz > DOS_POOL) { ret_l(a, 0); return; }
    uint16_t s = global_alloc(0, sz);
    if (!s) { ret_l(a, 0); return; }
    dos_used += global_size(s);
    uint16_t para = (uint16_t)(0x2000 + (dos_used >> 4));   /* plausible real-mode segment */
    ret_l(a, farret(para, s));
}
static void GlobalDOSFree(ApiCall *a) {
    uint16_t s = arg_w(a);
    uint32_t sz = global_size(s);
    if (sz && !global_free(s)) { dos_used -= sz < dos_used ? sz : dos_used; ret_w(a, 0); return; }
    ret_w(a, s);
}
static void GlobalPageLock(ApiCall *a) { arg_w(a); ret_w(a, 1); }
static void GlobalPageUnlock(ApiCall *a) { arg_w(a); ret_w(a, 0); }
static void LockSegment(ApiCall *a) { uint16_t s = arg_w(a); ret_w(a, s == 0xFFFF ? C->sreg[X86_DS] : s); }
static void UnlockSegment(ApiCall *a) { arg_w(a); ret_w(a, 0); }

/* ---------------------------------------------------------------- local memory (in DS) */
static void LocalInit(ApiCall *a) {
    uint16_t seg = arg_w(a), start = arg_w(a), end = arg_w(a);
    if (!seg) seg = C->sreg[X86_DS];
    ret_w(a, (uint16_t)local_init(seg, start, end));
}
static void LocalAlloc(ApiCall *a) { uint16_t fl = arg_w(a), sz = arg_w(a); ret_w(a, local_alloc(C->sreg[X86_DS], fl, sz)); }
static void LocalReAlloc(ApiCall *a) {
    uint16_t h = arg_w(a), sz = arg_w(a), fl = arg_w(a);
    ret_w(a, local_realloc(C->sreg[X86_DS], h, sz, fl));
}
static void LocalFree(ApiCall *a) { uint16_t h = arg_w(a); ret_w(a, local_free(C->sreg[X86_DS], h) ? h : 0); }
static void LocalLock(ApiCall *a) { ret_w(a, arg_w(a)); }
static void LocalUnlock(ApiCall *a) { arg_w(a); ret_w(a, 0); }
static void LocalSize(ApiCall *a) { uint16_t h = arg_w(a); ret_w(a, local_size(C->sreg[X86_DS], h)); }

/* ---------------------------------------------------------------- strings */
static void lstrcpy(ApiCall *a) {
    uint32_t d = arg_l(a); const char *s = arg_p(a);
    strcpy((char *)x86_farptr(C, d), s ? s : "");
    ret_l(a, d);
}
static void lstrcat(ApiCall *a) {
    uint32_t d = arg_l(a); const char *s = arg_p(a);
    strcat((char *)x86_farptr(C, d), s ? s : "");
    ret_l(a, d);
}
static void lstrcpyn(ApiCall *a) {
    uint32_t d = arg_l(a); const char *s = arg_p(a); int n = arg_sw(a);
    char *dp = x86_farptr(C, d);
    if (n > 0) { int i = 0; for (; i < n - 1 && s && s[i]; i++) dp[i] = s[i]; dp[i] = 0; }
    ret_l(a, d);
}
static void lstrlen(ApiCall *a) { const char *s = arg_p(a); ret_w(a, (uint16_t)(s ? strlen(s) : 0)); }

/* ---------------------------------------------------------------- modules */
static void GetModuleFileName(ApiCall *a) {
    uint16_t h = arg_w(a); char *buf = arg_p(a); int n = arg_sw(a);
    NEMod *m = win16_module_by_handle(h);
    if (!m) m = W.exe;
    char path[128];
    snprintf(path, sizeof path, "%s\\%s", W.dos_dir, m->file[0] ? m->file : m->name);
    if (n > 0) { strncpy(buf, path, (size_t)n - 1); buf[n - 1] = 0; }
    ret_w(a, (uint16_t)strlen(buf));
}
static void GetProcAddress(ApiCall *a) {
    uint16_t h = arg_w(a); uint32_t np = arg_l(a);
    NEMod *m = win16_module_by_handle(h);
    if (!m) { ret_l(a, 0); return; }
    if ((np >> 16) == 0) ret_l(a, ne_proc_address(m, (uint16_t)np));
    else ret_l(a, ne_proc_by_name(m, x86_farptr(C, np)));
}
static void LoadLibrary(ApiCall *a) {
    const char *name = arg_p(a);
    char nm[64]; const char *b = name;
    for (const char *p = name; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') b = p + 1;
    snprintf(nm, sizeof nm, "%s", b);
    int before = W.nmods;
    NEMod *m = ne_load(nm);
    if (!m) { ret_w(a, 2); return; }                    /* file not found */
    if (W.nmods != before) {
        /* run LibEntry of the newly loaded DLL(s) on the caller's stack */
        X86 *c = C;
        uint16_t sds = c->sreg[X86_DS], ses = c->sreg[X86_ES];
        X86Reg save[8]; memcpy(save, c->r, sizeof save);
        for (int i = before; i < W.nmods; i++) {
            NEMod *d = W.mods[i];
            if (d->is_system || !d->is_dll || !d->entry_cs) continue;
            x86_load_seg(c, X86_DS, d->hinst); DI_ = d->hinst; CX_ = d->heap; SI_ = 0;
            x86_load_seg(c, X86_ES, 0);
            x86_call_far(c, d->seg[d->entry_cs].sel, d->entry_ip);
        }
        uint16_t sp = c->r[X86_SP].w;
        memcpy(c->r, save, sizeof save); c->r[X86_SP].w = sp;
        x86_load_seg(c, X86_DS, sds); x86_load_seg(c, X86_ES, ses);
    }
    m->usage++;
    ret_w(a, m->hinst);
}
static void FreeLibrary(ApiCall *a) { arg_w(a); }
static void WinExec(ApiCall *a) { arg_l(a); arg_w(a); ret_w(a, 2); }

/* ---------------------------------------------------------------- directories, drives */
static void GetWindowsDirectory(ApiCall *a) {
    char *buf = arg_p(a); int n = arg_sw(a);
    const char *w = "C:\\WINDOWS";
    if (n > 0) { strncpy(buf, w, (size_t)n - 1); buf[n - 1] = 0; }
    ret_w(a, (uint16_t)strlen(w));
}
static void GetDriveType(ApiCall *a) { uint16_t d = arg_w(a); ret_w(a, d == 2 ? 3 : 0); }   /* only C: (fixed) */

/* ---------------------------------------------------------------- profile files */
static void ini_path(const char *file, char *out, size_t n) {
    char dos[300];
    if (!file) file = "WIN.INI";
    if (strchr(file, '\\') || strchr(file, ':')) snprintf(dos, sizeof dos, "%s", file);
    else snprintf(dos, sizeof dos, "C:\\WINDOWS\\%s", file);
    char host[600];
    win16_host_path(dos, host, sizeof host);
    /* the Win32 profile API needs a full path, or it looks in the real Windows folder */
    host_full_path(host, out, n);
}
static void GetPrivateProfileInt(ApiCall *a) {
    const char *app = arg_p(a), *key = arg_p(a); int16_t def = arg_sw(a); const char *file = arg_p(a);
    char p[600]; ini_path(file, p, sizeof p);
    ret_w(a, (uint16_t)host_ini_int(app, key, def, p));
}
static void GetPrivateProfileString(ApiCall *a) {
    const char *app = arg_p(a), *key = arg_p(a), *def = arg_p(a); char *buf = arg_p(a); int n = arg_sw(a);
    const char *file = arg_p(a);
    char p[600]; ini_path(file, p, sizeof p);
    ret_w(a, (uint16_t)host_ini_str(app, key, def ? def : "", buf, (unsigned)n, p));
}
static void WritePrivateProfileString(ApiCall *a) {
    const char *app = arg_p(a), *key = arg_p(a), *val = arg_p(a), *file = arg_p(a);
    char p[600]; ini_path(file, p, sizeof p);
    ret_w(a, (uint16_t)host_ini_write(app, key, val, p));
}
static void GetProfileString(ApiCall *a) {
    const char *app = arg_p(a), *key = arg_p(a), *def = arg_p(a); char *buf = arg_p(a); int n = arg_sw(a);
    char p[600]; ini_path("WIN.INI", p, sizeof p);
    ret_w(a, (uint16_t)host_ini_str(app, key, def ? def : "", buf, (unsigned)n, p));
}
static void WriteProfileString(ApiCall *a) {
    const char *app = arg_p(a), *key = arg_p(a), *val = arg_p(a);
    char p[600]; ini_path("WIN.INI", p, sizeof p);
    ret_w(a, (uint16_t)host_ini_write(app, key, val, p));
}

/* ---------------------------------------------------------------- OpenFile */
static void OpenFile(ApiCall *a) {
    const char *name = arg_p(a); uint8_t *of = arg_p(a); uint16_t style = arg_w(a);
    char full[128];
    if (strchr(name, ':') || name[0] == '\\') snprintf(full, sizeof full, "%s", name);
    else snprintf(full, sizeof full, "%s\\%s", W.dos_dir, name);
    for (char *p = full; *p; p++) *p = (char)toupper((unsigned char)*p);
    if (of) {
        memset(of, 0, 136);
        of[0] = 136; of[1] = 1;
        snprintf((char *)of + 8, 128, "%s", full);
    }
    if (style & 0x0100) { ret_w(a, 0); return; }                 /* OF_PARSE */
    if (style & 0x0200) {                                        /* OF_DELETE */
        char h[600];
        int ok = !win16_host_path(full, h, sizeof h) && !remove(h);
        ret_w(a, ok ? 1 : 0xFFFF); return;
    }
    int create = (style & 0x1000) != 0;
    int h = dos_file_open(full, style & 3, create);
    if (h < 0) { if (of) { of[2] = 2; } ret_w(a, 0xFFFF); return; }
    if (style & 0x4000) { dos_file_close(h); ret_w(a, 1); return; }   /* OF_EXIST */
    ret_w(a, (uint16_t)h);
}

static const ApiReg kernel_regs[] = {
    { "InitTask", InitTask }, { "WaitEvent", WaitEvent }, { "GetVersion", GetVersion },
    { "GetWinFlags", GetWinFlags }, { "GetCurrentTask", GetCurrentTask }, { "SetErrorMode", SetErrorMode },
    { "IsDBCSLeadByte", IsDBCSLeadByte }, { "GetModuleUsage", GetModuleUsage }, { "DOS3Call", DOS3Call },
    { "FatalExit", FatalExit }, { "FatalAppExit", FatalAppExit }, { "GetDOSEnvironment", GetDOSEnvironment },
    { "GlobalAlloc", GlobalAlloc }, { "GlobalReAlloc", GlobalReAlloc }, { "GlobalFree", GlobalFree },
    { "GlobalLock", GlobalLock }, { "GlobalSize", GlobalSize }, { "GlobalHandle", GlobalHandle },
    { "GlobalCompact", GlobalCompact }, { "GetFreeSpace", GetFreeSpace }, { "GlobalDOSAlloc", GlobalDOSAlloc },
    { "GlobalDOSFree", GlobalDOSFree }, { "GlobalPageLock", GlobalPageLock }, { "GlobalPageUnlock", GlobalPageUnlock },
    { "LockSegment", LockSegment }, { "UnlockSegment", UnlockSegment },
    { "LocalInit", LocalInit }, { "LocalAlloc", LocalAlloc }, { "LocalReAlloc", LocalReAlloc },
    { "LocalFree", LocalFree }, { "LocalLock", LocalLock }, { "LocalUnlock", LocalUnlock }, { "LocalSize", LocalSize },
    { "lstrcpy", lstrcpy }, { "lstrcat", lstrcat }, { "lstrcpyn", lstrcpyn }, { "lstrlen", lstrlen },
    { "GetModuleFileName", GetModuleFileName }, { "GetProcAddress", GetProcAddress },
    { "LoadLibrary", LoadLibrary }, { "FreeLibrary", FreeLibrary }, { "WinExec", WinExec },
    { "GetWindowsDirectory", GetWindowsDirectory }, { "GetDriveType", GetDriveType },
    { "GetPrivateProfileInt", GetPrivateProfileInt }, { "GetPrivateProfileString", GetPrivateProfileString },
    { "WritePrivateProfileString", WritePrivateProfileString }, { "GetProfileString", GetProfileString },
    { "WriteProfileString", WriteProfileString }, { "OpenFile", OpenFile },
    { 0, 0 }
};

void api_kernel_register(void) {
    (void)ptr_of;
    win16_register_all("KERNEL", kernel_regs);
}
