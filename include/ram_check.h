#ifndef RAM_CHECK_H
#define RAM_CHECK_H

#include <stdint.h>

/* Finds the RAM that can hold patterns besides the 12K of main RAM. Index 0 is the RAM under the OS ROM
 * ($C000-$CFFF, $D800-$F7FF), 1 to 16 are the 16K banks at $4000, as ram_portb[] selects them.
 *
 * Nothing says which of it the DOS uses, so ram_scan() makes a checksum of each part. A part whose checksum
 * is different after the DOS has read a file is one that the DOS keeps its buffers in. */
#define RAM_PARTS 17u

extern uint8_t  ram_portb[RAM_PARTS];
extern uint16_t ram_sums[RAM_PARTS];    /* from ram_scan() */
extern uint8_t  ram_there[RAM_PARTS];   /* from ram_find(): 1 = the machine has it */

void ram_scan(void);
void ram_find(void);                    /* leaves the RAM as it was */

#endif
