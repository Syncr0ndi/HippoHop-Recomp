#include "config.h"
#include "u8file.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void config_defaults(Config *c) {
    c->window_scale = 0;
    c->fullscreen = 0;
    c->smooth = 0;
    c->volume = 100;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int config_load(Config *c, const char *path) {
    FILE *f = u8fopen(path, "r");
    if (!f) return 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == ';' || *s == '#' || *s == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = s, *v = eq + 1, *e = eq;
        while (e > k && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        while (*v == ' ' || *v == '\t') v++;
        int n = atoi(v);
        if (!strcmp(k, "window_scale")) c->window_scale = clampi(n, 0, 6);
        else if (!strcmp(k, "fullscreen")) c->fullscreen = n != 0;
        else if (!strcmp(k, "smooth")) c->smooth = n != 0;
        else if (!strcmp(k, "volume")) c->volume = clampi(n, 0, 200);
    }
    fclose(f);
    return 1;
}

int config_save(const Config *c, const char *path) {
    FILE *f = u8fopen(path, "w");
    if (!f) return 0;
    fprintf(f,
            "; Hippo Hop (HippoHop-Recomp) settings\n"
            "[video]\n"
            "; 0 = largest size that fits your screen, or 1-6 times 640x480\n"
            "window_scale = %d\n"
            "; 1 = start in fullscreen (Alt+Enter toggles)\n"
            "fullscreen = %d\n"
            "; 0 = sharp pixels, 1 = smooth scaling\n"
            "smooth = %d\n"
            "[sound]\n"
            "; sound effects volume in percent (0-200); music uses the Windows MIDI synth\n"
            "volume = %d\n",
            c->window_scale, c->fullscreen, c->smooth, c->volume);
    fclose(f);
    return 1;
}
