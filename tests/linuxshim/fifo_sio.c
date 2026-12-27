/* fifo_sio.c - Linux shim for fifo_sio.h: there is no FIFO, so mod_loader.c reads the file itself */
#include "fifo_sio.h"

const char *fifo_open(const char *filename, const CioBookmark *bm, const uint8_t *check, uint16_t len)
{
    (void)filename; (void)bm; (void)check; (void)len;
    return "not an Atari";
}
uint8_t  copper_can_play(void) { return 0; }
uint16_t fifo_ram_base(void) { return 0; }
uint8_t  fifo_patterns(const uint8_t *check, uint16_t stage) { (void)check; (void)stage; return 1; }
uint8_t  patterns_by_fifo(uint32_t spare) { (void)spare; return 0; }
uint8_t  fifo_divisor(void) { return 0; }
uint8_t  fifo_skip(uint32_t n) { (void)n; return 1; }
uint8_t  fifo_begin(uint16_t dest, uint8_t ds_shift, uint8_t adpcm) { (void)dest; (void)ds_shift; (void)adpcm; return 1; }
uint8_t  fifo_convert(uint16_t n) { (void)n; return 1; }
uint8_t  fifo_end(void) { return 1; }
uint16_t fifo_written(void) { return 0; }
void     fifo_close(void) { }
