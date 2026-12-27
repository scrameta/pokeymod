/*
 * fifo_main.c - FIFO.XEX: turns PokeyMAX's SIO receive FIFO on for everything that uses SIO
 *
 *   FIFO        on for POKEY divisors 0-15
 *   FIFO n      on for divisors below n (1-63)
 *   FIFO OFF    off
 *
 * With the FIFO on, programs that read at high speed see an ordinary POKEY that doesn't lose bytes
 * when the screen or an interrupt keeps the 6502 busy. The setting stays through a cold reboot,
 * until the power goes off: PokeyMAX doesn't see a reset, and nothing is written to flash.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "pokeymax.h"

#define REG_SIOBORDER    0xD21Au    /* with the config window open: divisors below this use the FIFO */
#define REG_CAPABILITY2  0xD220u
#define CAP2_FIFO        0x08u
#define FIFO_BORDER_KEEP 0xC0u      /* + border, to $D20C: the border and its default */
#define DEFAULT_BORDER   16

static uint8_t has_fifo(void)
{
    uint8_t ok;
    POKE(REG_CFGUNLOCK, 0x3F);
    /* RESTRICT bit 7 is 0 on a core with CAPABILITY2 */
    ok = PEEK(REG_CFGID) == 1u && !(PEEK(REG_CFG_RESTRICT) & 0x80u) && (PEEK(REG_CAPABILITY2) & CAP2_FIFO);
    POKE(REG_CFGUNLOCK, 0x00);
    return ok;
}

static uint8_t get_border(void)
{
    uint8_t border;
    POKE(REG_CFGUNLOCK, 0x3F);
    border = PEEK(REG_SIOBORDER) & 0x3Fu;
    POKE(REG_CFGUNLOCK, 0x00);
    return border;
}

int main(int argc, char *argv[])
{
    int border = DEFAULT_BORDER;
    const char *arg = argc > 1 ? argv[1] : "";

    if ((arg[0] | 0x20) == 'o' && (arg[1] | 0x20) == 'f') {
        border = 0;
    } else if (*arg) {
        border = atoi(arg);
        if (border < 1 || border > 63) {
            printf("FIFO      on for divisors 0-15\n");
            printf("FIFO n    on for divisors below n\n");
            printf("FIFO OFF  off\n");
            return 1;
        }
    }

    if (!has_fifo()) {
        printf("This PokeyMAX core has no SIO FIFO.\n");
        return 1;
    }
    POKE(REG_CFGUNLOCK, FIFO_BORDER_KEEP | (uint8_t)border);
    if (get_border() != (uint8_t)border) {
        printf("The SIO FIFO setting didn't take.\n");
        return 1;
    }

    if (border) {
        printf("SIO FIFO on for POKEY divisors 0-%d,\n", border - 1);
        printf("until the power goes off.\n");
    } else {
        printf("SIO FIFO off.\n");
    }
    return 0;
}
