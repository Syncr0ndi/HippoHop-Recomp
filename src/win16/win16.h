/* Windows 3.1 environment for the recompiled game: NE module loader, selector-based memory,
 * and the API layer (KERNEL, USER, GDI, MMSYSTEM, ...) re-implemented in C.
 *
 * API calls: every system module gets a thunk selector. An import KERNEL.n is linked to
 * <KERNEL thunk>:n, so when the game calls it, CS is the thunk selector and IP the ordinal. The
 * dispatcher reads the Pascal arguments from the 16-bit stack (ApiCall), runs the handler and
 * returns to the caller with RETF argbytes.
 */
#pragma once
#include "x86.h"
#include <stddef.h>
#include <stdint.h>

/* ---------------------------------------------------------------- API names (generated) */
typedef struct { uint16_t ordinal; int16_t argbytes; const char *name, *args; } ApiName;
typedef struct { const char *module; const ApiName *names; } ApiModuleNames;
extern const ApiModuleNames win16_api_names[];

/* ---------------------------------------------------------------- API calls */
typedef struct ApiCall {
    X86 *c;
    uint32_t pos;          /* SS offset of the next argument to read (args are read first to last) */
    int argbytes;
    int no_ret;            /* handler did its own return / control transfer */
    int cdecl_;            /* C calling convention: arguments read upwards, caller pops */
    const char *name;
} ApiCall;
typedef void (*ApiFn)(ApiCall *a);

static inline uint16_t arg_w(ApiCall *a) {
    if (a->cdecl_) { uint16_t v = rd16(a->c, X86_SS, a->pos & 0xFFFF); a->pos += 2; return v; }
    a->pos -= 2; return rd16(a->c, X86_SS, a->pos & 0xFFFF);
}
static inline int16_t arg_sw(ApiCall *a) { return (int16_t)arg_w(a); }
static inline uint32_t arg_l(ApiCall *a) {
    if (a->cdecl_) { uint32_t v = rd32(a->c, X86_SS, a->pos & 0xFFFF); a->pos += 4; return v; }
    a->pos -= 4; return rd32(a->c, X86_SS, a->pos & 0xFFFF);
}
/* far pointer argument -> host pointer (NULL for a null far pointer) */
void *arg_p(ApiCall *a);
static inline void ret_w(ApiCall *a, uint16_t v) { a->c->r[X86_AX].w = v; }
static inline void ret_l(ApiCall *a, uint32_t v) { a->c->r[X86_AX].w = (uint16_t)v; a->c->r[X86_DX].w = (uint16_t)(v >> 16); }

/* register a handler: module "KERNEL", function name as in the API table (case-insensitive) */
void win16_register(const char *module, const char *name, ApiFn fn);
typedef struct { const char *name; ApiFn fn; } ApiReg;
void win16_register_all(const char *module, const ApiReg *regs);

/* ---------------------------------------------------------------- memory (w16_mem.c) */
enum { GMEM_FIXED = 0, GMEM_MOVEABLE = 2, GMEM_ZEROINIT = 0x40, GMEM_DDESHARE = 0x2000 };

void mem_init(X86 *c);
uint32_t lin_alloc(uint32_t size);           /* 16-byte aligned, zeroed; 0 on failure */
void lin_free(uint32_t lin);
uint16_t sel_alloc(unsigned count);          /* consecutive LDT entries; returns first selector */
void sel_free(uint16_t sel, unsigned count);
void sel_set(uint16_t sel, uint32_t base, uint32_t limit, uint16_t flags);
uint16_t global_alloc(uint16_t flags, uint32_t size);   /* returns handle (= selector) or 0 */
uint16_t global_realloc(uint16_t h, uint32_t size, uint16_t flags);
int global_free(uint16_t h);
uint32_t global_size(uint16_t h);
uint32_t global_base(uint16_t h);
uint16_t global_handle(uint16_t sel);        /* selector -> handle (0 if not a global block) */
uint32_t mem_free_bytes(void);
/* local heap inside a 16-bit data segment */
int local_init(uint16_t sel, uint16_t start, uint16_t end);
uint16_t local_alloc(uint16_t sel, uint16_t flags, uint16_t size);
uint16_t local_realloc(uint16_t sel, uint16_t h, uint16_t size, uint16_t flags);
int local_free(uint16_t sel, uint16_t h);
uint16_t local_size(uint16_t sel, uint16_t h);

/* ---------------------------------------------------------------- modules (ne_load.c) */
#define NE_MAX_SEGS 16
#define W16_MAX_MODS 16

typedef struct {
    char name[16];
    char file[64];               /* file name as on the disc, e.g. "T&PHIPPC.EXE" */
    int index;
    int is_dll, is_system;
    uint8_t *img; uint32_t img_size;
    uint16_t flags;
    int nseg;
    struct { uint16_t sel; uint32_t size, minalloc; uint16_t nflags; } seg[NE_MAX_SEGS + 1];
    uint16_t hmodule;            /* module handle (selector of a small module block) */
    uint16_t hinst;              /* instance = DGROUP selector (or hmodule when none) */
    uint16_t autodata, heap, stack;
    uint16_t entry_cs, entry_ip, ss, sp;
    uint16_t nent;
    struct { uint8_t seg, flags; uint16_t off; } *ent;   /* by ordinal */
    int nnames;
    struct { char name[64]; uint16_t ordinal; } *names;
    uint16_t thunk_sel;          /* system modules */
    ApiFn *handlers; const ApiName **api; int max_ord;
    int usage;
} NEMod;

typedef struct {
    X86 *c;
    NEMod *mods[W16_MAX_MODS];
    int nmods;
    char game_dir[520];          /* host folder with the game's files (UTF-8) */
    const char *dos_dir;         /* the folder the game sees, e.g. "C:\\HIPPOHOP" */
    NEMod *exe;
    uint16_t psp_sel, init_stack_sel, env_sel;
    int trace_api;
    int quit;
    int exit_code;
} Win16;

extern Win16 W;

NEMod *win16_system_module(const char *name);        /* KERNEL, USER, ... (created on demand) */
NEMod *win16_find_module(const char *name);
NEMod *ne_load(const char *name);                    /* load a game module + its game DLLs */
int ne_init_dlls(void);                              /* run LibEntry of every loaded DLL */
void ne_start_exe(NEMod *m, const char *cmdline);    /* set up registers for the EXE entry */
uint32_t ne_proc_address(NEMod *m, uint16_t ordinal); /* sel:off or 0 */
uint32_t ne_proc_by_name(NEMod *m, const char *name);
NEMod *win16_module_by_handle(uint16_t h);           /* hModule or hInstance */
const uint8_t *ne_resource(NEMod *m, uint16_t type, const char *type_name, uint16_t id, const char *name, uint32_t *size);

/* host side of the window system (set by the app; NULL = headless defaults) */
typedef struct {
    void (*pump)(void);                       /* poll host input; calls user_input_* */
    void (*present)(void);                    /* show g_screen with g_syspal */
    int (*message_box)(const char *text, const char *caption, unsigned type);
    void (*set_cursor_visible)(int visible);
} UserHost;
extern UserHost user_host;
void user_input_mouse(int x, int y, int buttons_down, int buttons_up);   /* screen coordinates */
void user_input_key(int vk, int down, int scancode);
void user_input_char(int ch);
void user_present_if_due(void);
/* current mouse cursor image (32x32 ARGB, alpha 0 = transparent), NULL when hidden */
typedef struct { int w, h, hx, hy; uint32_t argb[32 * 32]; } UserCursor;
const UserCursor *user_current_cursor(void);
/* the game asked to quit / the program has ended (set when PostQuitMessage runs) */
int user_quit_posted(void);
void user_request_close(void);      /* post WM_CLOSE to the game's main window */

void win16_init(X86 *c, const char *game_dir);
void win16_thunk(X86 *c);
void win16_int(X86 *c, int vec);
uint16_t win16_thunk_far(const char *module, const char *name, uint16_t *off);
/* Call a game callback (FAR PASCAL). `args` are 16-bit words in declaration order (a DWORD is two
 * words, high word first). All registers except DX:AX are preserved. Returns DX:AX. */
uint32_t win16_callback(uint32_t fp, const uint16_t *args, int nwords);
uint16_t win16_dgroup_of(uint16_t code_sel);

/* USER message queue (api_user.c) and MMSYSTEM timing (api_mmsystem.c) */
void win16_post_message(uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp);
void mm_poll(void);

/* host file names */
int win16_host_path(const char *dos_path, char *out, size_t size);   /* 0 = ok */

/* API module registrations */
void api_kernel_register(void);
void api_user_register(void);
void api_gdi_register(void);
void api_mmsystem_register(void);
void api_misc_register(void);
