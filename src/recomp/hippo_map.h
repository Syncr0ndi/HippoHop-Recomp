/* Code map of the game's five NE modules, made by tools/x86/x86map.py --export from the player's
 * own files: instruction start offsets and entry labels per code segment. Addresses only. */
#pragma once
#include <stdint.h>

typedef struct {
    const char *module;        /* NE module name, e.g. "JUNGLE" */
    int seg;                   /* NE segment number */
    uint32_t size;             /* bytes mapped */
    const uint8_t *starts;     /* bitmap: bit (ip & 7) of starts[ip >> 3] = an instruction starts at ip */
    const uint16_t *labels;    /* entry points: function starts, jump table targets, other roots */
    int nlabels;
    const uint16_t *funcs;     /* function starts (call targets and exported entries) */
    int nfuncs;
} HippoSegMap;

extern const HippoSegMap hippo_map[];
extern const int hippo_map_count;
