#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#ifdef __CC65__
#include <conio.h>
#else
typedef struct 
{
	uint8_t portb;
} PIADef;
static PIADef PIA;
#endif

#include "mod_app.h"
#include "mod_struct.h"
#include "memcpy_banked.h"
#include "mod_pattern_bank_loader.h"
#include "ram_check.h"
#include "pokeymax.h"

#pragma bss-name(push, "LOWBSS")
uint8_t pattern_buffer[PATTERN_BUFFER];
#pragma bss-name(pop)

//#pragma bss-name(push, "PATTERNBSS")
//static char pattern_buffer1[4096];
//static char pattern_buffer2[4096];
//static char pattern_buffer3[4096];
//#pragma bss-name(pop)

#ifdef __CC65__
static uint16_t first_sums[RAM_PARTS];

void patterns_before_dos(void)
{
    ram_scan();
    memcpy(first_sums, ram_sums, sizeof(first_sums));
}
#endif

static uint8_t slots;
static uint8_t ram_changed;         /* there are patterns in it already: its checksums say nothing any more */

/* One more 4K for patterns */
static void add_slot(uint8_t portb, uint16_t addr)
{
    if (slots >= sizeof(mod.pattern_portb)) return;
    mod.pattern_portb[slots] = portb;
    mod.pattern_bank_addr[slots] = (uint8_t *)addr;
    ++slots;
}

/* Tell the player where the patterns are, in 4K slots: first the 12K of main RAM above the program, then
 * the RAM under the OS, then the banks. Returns 1 if they don't fit. */
uint8_t find_pattern_ram(void)
{
    uint8_t i, j;
    uint8_t dos_ram = 0;

    mod.banks = mod.pattern_data_size>>12;
    if (mod.pattern_data_size&0x0fff) mod.banks+=1;
    slots = 0;

#ifdef __CC65__
    {
        uint16_t main_ram = 1 + *(uint16_t *)(0xe); //reserved 12k after app
        for (i = 0; i < 3u; i++) add_slot(0xFF, main_ram + ((uint16_t)i << 12));
    }

    if (!ram_changed) {                         /* or else the last look still holds */
        ram_find();
        ram_scan();
    }
    for (i = 0; i < RAM_PARTS; i++) {
        if (!ram_there[i]) continue;
        if (ram_sums[i] != first_sums[i]) {     /* the DOS has written there */
            dos_ram |= i ? 2u : 1u;
            continue;
        }
        if (i == 0u) {
            // OS = 0xc000 to 0xffff, with the hardware at 0xd000 to 0xd7ff
            // 0x2f4 is chbase, normally E0 -> this will blip out from time to time
            add_slot(ram_portb[0], 0xc000);
            add_slot(ram_portb[0], 0xd800);
            add_slot(ram_portb[0], 0xe800);
        } else {
            for (j = 0; j < 4u; j++) add_slot(ram_portb[i], 0x4000 + ((uint16_t)j << 12));
        }
    }
#else
    for (i = 0; i < 64u; i++) {
        j = i >> 2;
        add_slot(0x83 | ((j & 0x03) << 2) | ((j & 0x0c) << 3), 0x4000 + ((uint16_t)(i & 3u) << 12));
    }
#endif

    printf("Pattern RAM: %uK of %uK\n", (unsigned)mod.banks * 4u, (unsigned)slots * 4u);
    if (dos_ram & 1u) printf("The DOS uses the RAM under the OS\n");
    if (dos_ram & 2u) printf("The DOS uses a RAM bank\n");
    if (mod.banks > slots) {
        printf("Not enough RAM for the patterns.\n");
        return 1;
    }
    return 0;
}

uint16_t pattern_stage;
uint8_t  patterns_staged;

#ifdef __CC65__
uint8_t patterns_by_fifo(uint32_t spare)
{
    uint8_t n = mod.banks < 3u ? mod.banks : 3u;    /* 4K parts in main RAM */

    pattern_stage = 0u - ((uint16_t)n << 12);       /* the end of sample RAM */
    if (spare < ((uint16_t)n << 12)) {
        if (mod.banks + 3u > slots) return 0;
        slots -= 3u;
        memmove(mod.pattern_portb, mod.pattern_portb + 3, slots);
        memmove(mod.pattern_bank_addr, mod.pattern_bank_addr + 3, slots * 2u);
    }
    ram_changed = 1;
    return 1;
}

/* This overwrites the code in HIGH. */
static void patterns_from_stage(void)
{
    uint8_t i, page;
    POKE(REG_RAMADDRL, 0);
    POKE(REG_RAMADDRH, pattern_stage >> 8);
    for (i = 0; i < mod.banks && mod.pattern_portb[i] == 0xFFu; i++) {
        for (page = 0; page < 16u; page++) ram_to_bank(mod.pattern_bank_addr[i] + ((uint16_t)page << 8), 0, 0xFF);
    }
}
#endif

uint8_t load_patterns_to_banks(void)
{
    uint8_t *to;
    uint8_t i;
    uint8_t f_ok;
    uint32_t pattern_data_pos;

#ifdef __CC65__
    if (patterns_staged) {
        patterns_from_stage();
        return 0;
    }
#endif
    if (find_pattern_ram()) return 1;

    // Load the pattern data
    f_ok = cio_open(mod.filename)==0;
    pattern_data_pos = 0;
    printf("Loading patterns\nsize %ld into %d banks\n",mod.pattern_data_size,mod.banks);
    if (f_ok)
    {
        cio_point(&mod.pattern_bookmark);  // instant jump via NOTE/POINT

        while (pattern_data_pos<mod.pattern_data_size)
        {
            printf("%8ld/%8ld",pattern_data_pos,mod.pattern_data_size);
#ifdef __CC65__
            gotox(0);
#else
	    PIA.portb = 0xff;
#endif	  
            i = pattern_data_pos>>12;
            if (i>=mod.banks)
            {
                printf("No enough ram for patterns");
                break;
            }
            if ((mod.pattern_portb[i]&0x11) == 0x11) // Main mem
            {
                to = (uint8_t *)(mod.pattern_bank_addr[i]+(uint16_t)(pattern_data_pos&0x0fff));
                cio_read(to,1024);
            }
            else
            {
                cio_read(pattern_buffer,1024);
                memcpy_banked((uint8_t *)(mod.pattern_bank_addr[i] + (uint16_t)(pattern_data_pos&0x0fff)), pattern_buffer, 1024, mod.pattern_portb[i],PIA.portb,0x40);
            }
	    pattern_data_pos+=1024;
        }
        printf("%8ld/%8ld",pattern_data_pos,mod.pattern_data_size);

        cio_close();
    }
    return !f_ok;
}
