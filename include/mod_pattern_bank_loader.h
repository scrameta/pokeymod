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

/* The sum of the pattern data, if the loader has seen the right bytes: load_patterns_to_banks() compares it. */
extern uint16_t pattern_sum;
extern uint8_t  pattern_sum_known;
void pattern_sum_add(const uint8_t *data, uint16_t n);
/* Looks at the RAM once more, as the DOS has read more by now. 1 = error */
uint8_t load_patterns_to_banks(void);

#endif /* MODPATTERNBANKLOADER_H */
