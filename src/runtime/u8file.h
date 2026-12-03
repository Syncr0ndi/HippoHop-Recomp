#pragma once
#include <stdio.h>
/* All paths in this project are UTF-8. */
FILE *u8fopen(const char *path, const char *mode);
int u8mkdir(const char *path);                    /* 1 if created or already present */
int u8rename(const char *from, const char *to);   /* replaces the destination */
