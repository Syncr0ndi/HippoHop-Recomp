/* Headless boot test: loads the game's modules from a folder (or an .iso) and runs them under the
 * interpreter until the program exits or reaches something not implemented yet.
 *
 *   hippo_boot_test <game folder | disc.iso>
 *   hippo_boot_test --iso-list <disc.iso> [dir]
 *
 * Environment: HIPPO_APITRACE=1 (log every Windows call), HIPPO_LOADTRACE=1 (module layout).
 */
#include "iso9660.h"
#include "u8file.h"
#include "win16.h"
#include "x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void list_cb(void *ctx, const char *name, uint32_t size, int is_dir) {
    (void)ctx;
    printf("%-14s %10u %s\n", name, size, is_dir ? "<DIR>" : "");
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "--iso-list")) {
        Iso iso;
        if (iso_open(&iso, argv[2])) { fprintf(stderr, "can't open ISO %s\n", argv[2]); return 1; }
        printf("volume: %s\n", iso.volume);
        int rc = iso_list(&iso, argc > 3 ? argv[3] : "", list_cb, NULL);
        iso_close(&iso);
        return rc ? 1 : 0;
    }
    if (argc < 2) { fprintf(stderr, "usage: %s <game folder>\n", argv[0]); return 2; }

    X86 *c = calloc(1, sizeof *c);
    c->mem = calloc(1, X86_MEM_SIZE);
    c->ldt = calloc(X86_LDT_SIZE, sizeof(X86Desc));
    if (!c->mem || !c->ldt) { fprintf(stderr, "out of memory\n"); return 1; }
    x87_init(c);
    c->cycles = 20000;

    win16_init(c, argv[1]);
    char wdir[600];
    snprintf(wdir, sizeof wdir, "%s/windows", argv[1]);
    u8mkdir(wdir);

    NEMod *exe = ne_load("T&PHIPPC.EXE");
    if (!exe) { fprintf(stderr, "can't load T&PHIPPC.EXE from %s\n", argv[1]); return 1; }
    printf("modules loaded: %d\n", W.nmods);
    for (int i = 0; i < W.nmods; i++)
        printf("  %-9s %s hinst %04X%s\n", W.mods[i]->name, W.mods[i]->is_system ? "system" : W.mods[i]->file,
               W.mods[i]->hinst, W.mods[i]->is_dll ? "" : " (exe)");
    clock_t t0 = clock();
    if (ne_init_dlls()) return 1;
    printf("DLLs initialised\n");
    ne_start_exe(exe, "");
    x86_run(c);
    printf("program ended: exit code %d, %llu instructions, %.2f s\n", W.exit_code,
           (unsigned long long)c->insns, (double)(clock() - t0) / CLOCKS_PER_SEC);
    return 0;
}
