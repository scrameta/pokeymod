/*
 * cop_player.c - playing the MOD on PokeyMAX's copper (see cop_player.h)
 *
 * This part runs seldom: the start and the end, and cop_row_done() for rows that change the song's position or
 * the tempo. The IRQ that hands over the rows is in cop_row.s.
 */
#include <stdint.h>
#include <atari.h>

#include "pokeymax.h"
#include "pokeymax_hw.h"
#include "mod_struct.h"
#include "modplayer.h"
#include "cop_player.h"
#include "modplay_cop.h"

extern const uint16_t finetune_ratio[16];

#define REG_CCTRL   0xD295u
#define REG_CADDRL  0xD296u
#define REG_CADDRH  0xD297u
#define REG_CSTART  0xD298u
#define REG_CSIG    0xD29Au
#define REG_CTICKL  0xD29Bu
#define REG_CTICKH  0xD29Cu
#define REG_CBASE   0xD29Du

#define CCTRL_RUN     0x01u
#define CCTRL_STOPALL 0x02u
#define CCTRL_FROZEN  0x20u
#define CCTRL_LATCH   0x40u
#define IRQ_COPPER    0x10u

#define FIRST_PERIOD  428u          /* C-2, before there is a note */

/* The tick period in scanlines is this / BPM. PAL: one frame at 125 BPM */
#define LINES_PAL   39000u
#define LINES_NTSC  39250u          /* 15700 lines a second * 2.5 */

/* where to go after the row, and the pattern loop (E6x) */
static uint8_t jump, jump_order, jump_row;
static uint8_t loop_row[MOD_CHANNELS], loop_count[MOD_CHANNELS];

/* Find the row cop_order, cop_row in the patterns. */
static void find_row(void)
{
    uint8_t pattern = mod.order_table[cop_order];
    uint8_t bank = pattern >> 2;
    cop_portb = mod.pattern_portb[bank];
    cop_row_ptr = mod.pattern_bank_addr[bank]
                + (((uint16_t)(pattern & 3u) << 10) | ((uint16_t)cop_row << 4));
}

static void set_ctick(void)
{
    cop_ctick = (mod.vbi_hz == NTSC_VBI_HZ ? LINES_NTSC : LINES_PAL) / mod.bpm;
}

static void row_effects(void)
{
    uint8_t i, ch, par;
    for (i = 0; i < cop_effects; i++) {
        par = cop_param[i];
        switch (cop_effect[i]) {
          case FX_SET_SPEED:
            if (par == 0u) break;
            if (par < 32u) cop_speed = par;
            else if (par != mod.bpm) {
                mod.bpm = par;
                set_ctick();
                cop_tempo = 1;
            }
            break;
          case FX_POSITION_JUMP:
            jump = 1;
            jump_order = par;
            jump_row = 0;
            break;
          case FX_PATTERN_BREAK:
            if (!jump) jump_order = cop_order + 1u;
            jump = 1;
            jump_row = (par >> 4) * 10u + (par & 0x0Fu);
            if (jump_row >= MOD_ROWS_PER_PAT) jump_row = 0;
            break;
          default:                                      /* E6x, EEx */
            ch = cop_channel[i];
            if ((par & 0xF0u) == (EFX_PATTERN_DELAY << 4)) cop_holds = par & 0x0Fu;
            else if ((par &= 0x0Fu) == 0u) loop_row[ch] = cop_row;
            else {
                if (loop_count[ch] == 0u) loop_count[ch] = par;
                else if (--loop_count[ch] == 0u) break;
                jump = 1;
                jump_order = cop_order;
                jump_row = loop_row[ch];
            }
            break;
        }
    }
}

void cop_row_done(void)
{
    if (cop_holds) {
        cop_held = 1;
        if (--cop_holds) return;
    } else {
        row_effects();
        if (cop_holds) return;
    }
    if (jump) {
        jump = 0;
        cop_order = jump_order;
        cop_row = jump_row;
    } else if (++cop_row >= MOD_ROWS_PER_PAT) {
        cop_row = 0;
        cop_order++;
    }
    if (cop_order >= mod.song_length) cop_order = 0;
    find_row();
}

/* ------------------------------------------------------------------ start and end */

static void ram_at(uint16_t a)
{
    POKE(REG_RAMADDRL, a & 0xFFu);
    POKE(REG_RAMADDRH, a >> 8);
}

static uint16_t table;

/* Four table entries of a sample: address and length - 1 */
static void put_piece(uint16_t addr, uint16_t len)
{
    --len;
    ram_at(table);          POKE(REG_RAMDATA, addr & 0xFFu);
    ram_at(table + 0x20u);  POKE(REG_RAMDATA, addr >> 8);
    ram_at(table + 0x40u);  POKE(REG_RAMDATA, len & 0xFFu);
    ram_at(table + 0x60u);  POKE(REG_RAMDATA, len >> 8);
}

static void put_sample(uint8_t n)
{
    SampleInfo *si = &mod.samples[n];
    uint16_t start = PLAY_SILENCE, length = 2, loop = PLAY_SILENCE, loop_length = 2;
    uint8_t  adpcm = 0, v;

    if (n != 0u && si->length != 0u && si->pokeymax_len != 0u) {
        start = si->pokeymax_addr;
        length = si->length;
        adpcm = SI_IS_ADPCM(si);
        if (SI_HAS_LOOP(si) && si->loop_len > 2u) {
            loop_length = si->loop_len;
            if (adpcm) {
                /* two pieces, each encoded from a fresh state: up to the loop, and the loop */
                loop = start + ((si->loop_start + 1u) >> 1);
                length = si->loop_start ? si->loop_start : loop_length;
            } else {
                loop = start + si->loop_start;
            }
        } else if (adpcm) {
            length = si->length << 1;
        }
    }
    table = PLAY_S_START + n;
    put_piece(start, length);
    table = PLAY_S_LOOP + n;
    put_piece(loop, loop_length);

    ram_at(PLAY_S_VOL + n);
    POKE(REG_RAMDATA, n ? si->volume : 0);
    /* finetune -8..-1 is what to add to the period, in 1/256; 1..7 is the factor. 0: nothing to do */
    v = SI_FINETUNE(si) ? (uint8_t)finetune_ratio[(uint8_t)(SI_FINETUNE(si) + 8)] : 0;
    ram_at(PLAY_S_FINE + n);
    POKE(REG_RAMDATA, n ? v : 0);
    ram_at(PLAY_S_SHIFT + n);
    POKE(REG_RAMDATA, SI_DS_SHIFT(si));
    ram_at(PLAY_S_MODE + n);
    POKE(REG_RAMDATA, adpcm ? 64 : 0);
}

/* The channels play silence, from which the copper starts the samples. */
static void quiet(void)
{
    uint8_t ch;
    for (ch = 1; ch <= MOD_CHANNELS; ch++) {
        POKE(REG_CHANSEL, ch);
        POKE(REG_VOL,   0);
        POKE(REG_ADDRL, PLAY_SILENCE & 0xFFu);
        POKE(REG_ADDRH, PLAY_SILENCE >> 8);
        POKE(REG_LENL,  1);
        POKE(REG_LENH,  0);
        POKE(REG_PERL,  FIRST_PERIOD & 0xFFu);
        POKE(REG_PERH,  FIRST_PERIOD >> 8);
    }
}

/* The registers of a channel's thread, R0-R11, from 16 on in its context area (modplay.cop) */
static void put_registers(uint8_t ch)
{
    uint8_t i;
    ram_at((uint16_t)ch * 64u + 16u);
    for (i = 0; i < 2u; i++) {                              /* the period, and the target */
        POKE(REG_RAMDATAINC, FIRST_PERIOD & 0xFFu);
        POKE(REG_RAMDATAINC, FIRST_PERIOD >> 8);
    }
    for (i = 4; i < 12u; i++) POKE(REG_RAMDATAINC, i == 10u ? ch * 4u : 0);
}

static void put_ctick(uint16_t n)
{
    POKE(REG_CTICKL, n & 0xFFu);
    POKE(REG_CTICKH, n >> 8);
}

void cop_play(void)
{
    uint16_t i;
    uint8_t  ch;

    POKE(REG_CCTRL,  CCTRL_STOPALL);
    POKE(REG_DMA,    0);
    POKE(REG_IRQEN,  0);
    POKE(REG_IRQACT, 0);
    POKE(REG_SAMCFG, SAMCFG_8BIT_ALL);

    ram_at(PLAY_ORG);
    for (i = 0; i < PLAY_SIZE; i++) POKE(REG_RAMDATAINC, play_code[i]);
    for (ch = 0; ch <= MOD_MAX_SAMPLES; ch++) put_sample(ch);
    quiet();
    POKE(REG_DMA, 0x0F);

    mod.vbi_hz = mod_detect_vbi_hz();
    mod.playing = 1;
    cop_speed = mod.speed;
    cop_order = cop_row = 0;
    cop_held = cop_holds = 0;
    jump = 0;
    for (ch = 0; ch < MOD_CHANNELS; ch++) loop_row[ch] = loop_count[ch] = 0;
    find_row();
    set_ctick();
    cop_buffer = 0;
    __asm__("sei");
    cop_row_send();                                         /* the first row. The copper asks for the others */
    __asm__("cli");
    put_ctick(cop_ctick);
    cop_tempo = 0;

    cop_irq_install();
    POKE(REG_IRQEN, IRQ_COPPER);
    POKE(REG_CADDRL, PLAY_PLAY & 0xFFu);
    POKE(REG_CADDRH, PLAY_PLAY >> 8);
    POKE(REG_CBASE, 0x80);
    for (ch = 0; ch < MOD_CHANNELS; ch++) {
        put_registers(ch);
        POKE(REG_CSTART, ch);
        while (PEEK(REG_CCTRL) & CCTRL_LATCH) { }
    }
    POKE(REG_CCTRL, CCTRL_RUN);
}

void cop_stop(void)
{
    mod.playing = 0;
    POKE(REG_CCTRL, CCTRL_STOPALL);
    POKE(REG_IRQEN, 0);
    cop_irq_remove();
    quiet();
    POKE(REG_DMA, 0);
    put_ctick(0);
}

void cop_pause(uint8_t on)
{
    uint8_t ch;
    if (!on) {
        POKE(REG_CCTRL, CCTRL_RUN);                         /* the next tick sets the volumes again */
        return;
    }
    POKE(REG_CCTRL, 0);
    while (!(PEEK(REG_CCTRL) & CCTRL_FROZEN)) { }
    for (ch = 1; ch <= MOD_CHANNELS; ch++) {
        POKE(REG_CHANSEL, ch);
        POKE(REG_VOL, 0);
    }
}
