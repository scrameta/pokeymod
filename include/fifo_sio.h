/*
 * fifo_sio.h - sample loading through PokeyMAX's SIO receive FIFO and copper
 *
 * The 6502 only sends the SIO command frames. The copper (copper/modload.cop) takes each sector
 * from the FIFO, checks it and turns the sector before into sample data in PokeyMAX RAM: PCM,
 * averaged PCM, or IMA ADPCM. The samples never pass through the Atari's memory.
 *
 * It reads disk sectors itself, past the DOS, so it has to find the file on the disk. That works on
 * SpartaDOS disks, and on DOS 2 and MyDOS disks through NOTE. Whenever something doesn't fit,
 * fifo_open() says why and the CIO loader does the work.
 */
#ifndef FIFO_SIO_H
#define FIFO_SIO_H

#include <stdint.h>
#include "cio_file.h"

/* Find out if the FIFO loader can be used for this file, and open it.
 * bm: the bookmark of a position in the file.
 * check, len: the file's bytes from there on, to be sure that it is the same file.
 * Returns 0 if it can be used, or else a reason to print. */
const char *fifo_open(const char *filename, const CioBookmark *bm, const uint8_t *check, uint16_t len);

/* The core can play the MOD with the copper (cop_player.h). */
uint8_t copper_can_play(void);

/* The first sample RAM address that is free for samples while the copper loads or plays. */
uint16_t fifo_ram_base(void);

/* The POKEY divisor in use: 0 = 127 kbps */
uint8_t fifo_divisor(void);

/* Load the patterns to where find_pattern_ram() wants them, after fifo_open(). check[] is fifo_open()'s: the
 * first 256 bytes. Those for main RAM go to sample RAM from stage on, as this code is still there; stage is
 * for the first of them. 1 = read error */
uint8_t fifo_patterns(const uint8_t *check, uint16_t stage);

/* The file is in a PC folder that AspeQt or RespeQt shows as a disk. If fifo_open() fails then, the DOS has lost its place in the file. */
extern uint8_t fifo_in_folder;

/* Go on n bytes further in the file. Like all the following: returns 0 if all is well. */
uint8_t fifo_skip(uint32_t n);

/* A piece of sample data starts, at dest in sample RAM.
 * ds_shift: average 1 << ds_shift samples into one. adpcm: encode with a fresh predictor. */
uint8_t fifo_begin(uint16_t dest, uint8_t ds_shift, uint8_t adpcm);

/* The next n bytes of the file go into the piece. Returns before the copper is done with them. */
uint8_t fifo_convert(uint16_t n);

/* The piece ends. Its length is in fifo_written() afterwards. */
uint8_t fifo_end(void);

/* Bytes of sample data that the piece has so far. */
uint16_t fifo_written(void);

/* Stop the copper and give the serial port back to the OS. */
void fifo_close(void);

#endif
