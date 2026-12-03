/* USER: windows, messages, input, painting. */
#include "win16.h"
#include <string.h>

typedef struct { uint16_t hwnd, msg, wp; uint32_t lp, time; int16_t x, y; } Msg16;
static Msg16 queue[256];
static int qhead, qtail;

void win16_post_message(uint16_t hwnd, uint16_t msg, uint16_t wp, uint32_t lp) {
    int n = (qtail + 1) & 255;
    if (n == qhead) return;   /* full: drop, as Windows 3.1 did with its 8-message queue */
    queue[qtail] = (Msg16){ hwnd, msg, wp, lp, 0, 0, 0 };
    qtail = n;
}

void api_user_register(void) { (void)queue; }
