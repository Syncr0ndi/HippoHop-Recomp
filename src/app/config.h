/* hippohop.ini: player settings next to the exe. */
#pragma once

typedef struct {
    int window_scale;      /* 0 = largest that fits the desktop, else 1-6 */
    int fullscreen;        /* 0/1 */
    int smooth;            /* 0 = sharp pixels, 1 = smooth scaling */
    int volume;            /* game sound (wave output), percent 0-200 */
} Config;

void config_defaults(Config *c);
int  config_load(Config *c, const char *path);      /* 1 if the file existed */
int  config_save(const Config *c, const char *path);
