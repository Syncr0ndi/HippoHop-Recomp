/* Minimal ISO 9660 reader: find and extract files from the player's disc image. */
#pragma once
#include <stdint.h>
#include <stdio.h>

typedef struct {
    FILE *f;
    uint32_t root_lba, root_size;
    uint32_t block;           /* logical block size (2048) */
    char volume[33];
} Iso;

int iso_open(Iso *iso, const char *path);          /* 0 = ok; UTF-8 path */
void iso_close(Iso *iso);
/* path like "HIPPOHOP/T&PHIPPC.EXE", case-insensitive; returns 0 when found */
int iso_find(Iso *iso, const char *path, uint32_t *lba, uint32_t *size);
/* reads a whole file into a malloc'd buffer; returns NULL when missing */
uint8_t *iso_read(Iso *iso, const char *path, uint32_t *size);
/* calls fn for every file in a directory (name without ";1") */
int iso_list(Iso *iso, const char *dir, void (*fn)(void *ctx, const char *name, uint32_t size, int is_dir), void *ctx);
