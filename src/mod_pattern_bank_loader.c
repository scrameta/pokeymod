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

    slots = 0;
    mod.banks = mod.pattern_data_size>>12;
    if (mod.pattern_data_size&0x0fff) mod.banks+=1;

#ifdef __CC65__
    {
        uint16_t main_ram = 1 + *(uint16_t *)(0xe); //reserved 12k after app
        for (i = 0; i < 3u; i++) add_slot(0xFF, main_ram + ((uint16_t)i << 12));
    }

    ram_find();
    ram_scan();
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

uint16_t pattern_sum;
uint8_t  pattern_sum_known;

void pattern_sum_add(const uint8_t *data, uint16_t n)
{
    while (n--) pattern_sum += *data++;
}

uint8_t load_patterns_to_banks(void)
{
    uint8_t *to;
    uint16_t right_sum = pattern_sum;
    uint8_t i;
    uint8_t f_ok;
    uint32_t pattern_data_pos;

    if (find_pattern_ram()) return 1;

    // Load the pattern data
    pattern_sum = 0;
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
                if (pattern_sum_known) pattern_sum_add(to,1024);
            }
            else
            {
                cio_read(pattern_buffer,1024);
                if (pattern_sum_known) pattern_sum_add(pattern_buffer,1024);
                memcpy_banked((uint8_t *)(mod.pattern_bank_addr[i] + (uint16_t)(pattern_data_pos&0x0fff)), pattern_buffer, 1024, mod.pattern_portb[i],PIA.portb,0x40);
            }
	    pattern_data_pos+=1024;
        }
        printf("%8ld/%8ld",pattern_data_pos,mod.pattern_data_size);

        cio_close();
        if (pattern_sum_known && pattern_sum != right_sum)
        {
            printf("\nThe DOS read other patterns: this PC\nfolder needs loading without /F.\n");
            return 1;
        }
    }
    return !f_ok;
}
