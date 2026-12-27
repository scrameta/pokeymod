#ifndef MODPATTERNBANKLOADER_H
#define MODPATTERNBANKLOADER_H

#include <stdint.h>

/* Before the DOS opens the MOD: a first look at the RAM, to find out what the DOS uses. */
void patterns_before_dos(void);
/* When the MOD's header is known: choose the RAM for the patterns. 1 = not enough */
uint8_t find_pattern_ram(void);
/* Looks at the RAM once more, as the DOS has read more by now. 1 = error */
uint8_t load_patterns_to_banks(void);

#endif /* MODPATTERNBANKLOADER_H */
