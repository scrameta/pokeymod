/*
 * cop_player.h - playing the MOD on PokeyMAX's copper (copper/modplay.cop)
 *
 * The copper plays the channels: notes, loops and all effects. The 6502 hands over one row at a time, in an IRQ
 * that comes once a row, and looks after the song's position and the tempo.
 */
#ifndef COP_PLAYER_H
#define COP_PLAYER_H

#include <stdint.h>

/* The first sample RAM address for samples. Below it are the copper's program and tables. */
#define COP_PLAYER_SAMPLES 0x0800u

/* From cop_play() to cop_stop() the copper has the sample engine and the sample RAM. */
void cop_play(void);
void cop_stop(void);
void cop_pause(uint8_t on);

/* src/cop_row.s: the IRQ handler, and what it shares with cop_player.c */
void cop_irq_install(void);
void cop_irq_remove(void);
void cop_row_send(void);            /* the next row to buffer cop_buffer. With interrupts off */

extern uint8_t        cop_buffer;   /* 0 or 1 */
extern const uint8_t *cop_row_ptr;  /* the next row, and the PORTB value to see it */
extern uint8_t        cop_portb;
extern uint8_t        cop_row;      /* its number */
extern uint8_t        cop_order;    /* its place in the order table */
extern uint8_t        cop_now_row, cop_now_order;     /* the ones that play now, for the screen */
extern uint8_t        cop_speed;
extern uint8_t        cop_held;     /* 1: the row sent is the last one again (EEx) */
extern uint8_t        cop_holds;    /* how often the last row still has to be sent again */
extern uint8_t        cop_tempo;    /* 1: a new tick period, for when the row sent last begins */
extern uint16_t       cop_ctick;
extern uint8_t        cop_effects;  /* effects in the row sent that need cop_row_done() */
extern uint8_t        cop_effect[4], cop_param[4], cop_channel[4];

void cop_row_done(void);            /* cop_player.c: act on them, and go to the next row */

#endif
