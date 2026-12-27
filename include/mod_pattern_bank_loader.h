#ifndef MODPATTERNBANKLOADER_H
#define MODPATTERNBANKLOADER_H

#include <stdint.h>

/* Before the DOS opens the MOD: a first look at the RAM, to find out what the DOS uses. */
void patterns_before_dos(void);
/* When the MOD's header is known: choose the RAM for the patterns. 1 = not enough */
uint8_t find_pattern_ram(void);
/* load_patterns_to_banks()'s buffer, below the RAM banks. Before that, mod_load() uses it. */
#define PATTERN_BUFFER 1024
extern uint8_t pattern_buffer[PATTERN_BUFFER];

/* Can the FIFO loader load the patterns, with this much sample RAM to spare? pattern_stage = the sample RAM for the
 * 4K parts that belong in main RAM. If there isn't enough, main RAM isn't used, if there is other RAM. 0 = no */
uint8_t patterns_by_fifo(uint32_t spare);
extern uint16_t pattern_stage;
/* 1: the patterns have been loaded, but main RAM's are still in sample RAM */
extern uint8_t  patterns_staged;

/* Copy from sample RAM to a pattern's RAM (ram_to_bank.s) */
void __fastcall__ ram_to_bank(uint8_t *dst, uint8_t n, uint8_t portb);

/* The last step, over the code in HIGH: from sample RAM if patterns_staged, or else through the DOS. That
 * looks at the RAM once more, as the DOS has read more by now. 1 = error */
uint8_t load_patterns_to_banks(void);

#endif /* MODPATTERNBANKLOADER_H */
