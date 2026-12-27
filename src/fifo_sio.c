/*
 * fifo_sio.c - sample loading through PokeyMAX's SIO receive FIFO and copper (see fifo_sio.h)
 *
 * Two sector buffers in sample RAM take turns. While the copper's thread 0 receives a sector into
 * one, thread 1 converts the sector before from the other. The rule that keeps them apart: before a
 * buffer is read or a new sector is ordered into it, wait_cv() waits for thread 1.
 *
 * This file's code is only in memory until load_patterns_to_banks(): no code after that may call it.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <6502.h>
#include "pokeymax.h"
#include "fifo_sio.h"

#ifndef FIFO_TEST                   /* fifo_test.c includes this file */
#include "pokeymax_hw.h"
#include "memcpy_banked.h"
#include "mod_struct.h"
#include "mod_pattern_bank_loader.h"
#pragma code-name("HIGHCODE")
#pragma rodata-name("HIGHRO")
#endif

#include "modload_cop.h"

uint8_t fifo_in_folder;
static char full[128];              /* find_file()'s path */
static char reason[170];            /* why the FIFO can't be used */

/* POKEY 1 */
#define REG_AUDF3   0xD204u
#define REG_AUDC3   0xD205u
#define REG_AUDF4   0xD206u
#define REG_AUDC4   0xD207u
#define REG_LEVEL   0xD20Bu         /* bytes in the FIFO, with SIOCTL_LEVEL */
#define REG_SEROUT  0xD20Du
#define REG_SERIN   0xD20Du
#define REG_SKCTL   0xD20Fu
/* the copper */
#define REG_CCTRL   0xD295u
#define REG_CADDRL  0xD296u
#define REG_CADDRH  0xD297u
#define REG_CSTART  0xD298u
#define REG_CKILL   0xD299u
#define REG_CSIG    0xD29Au
#define REG_CTICKL  0xD29Bu
#define REG_CTICKH  0xD29Cu
#define REG_CBASE   0xD29Du
#define REG_CPARAM  0xD29Eu
#define CCTRL_RUN     0x01u
#define CCTRL_STOPALL 0x02u
#define CCTRL_MS      0x08u         /* CTICK is in ms */
#define CCTRL_LATCH   0x40u
/* with the config window open */
#define REG_SIOBORDER   0xD21Au
#define REG_CAPABILITY2 0xD220u
#define REG_SIOCTL      0xD222u
#define CAP2_NEEDED     0x0Eu   /* copper, 64K sample RAM, SIO FIFO */
#define CAP2_PLAYER     0x06u   /* copper, 64K sample RAM */
#define SIOCTL_LEVEL    0x08u
/* the Atari */
#define PORTB       0xD301u
#define PBCTL       0xD303u
#define VCOUNT      0xD40Bu
#define SSKCTL      0x0232u
#define DCB         ((uint8_t *)0x0300)
#define SDX_FLAG    0x0700u     /* 'S' on SpartaDOS */
#define SDX_PATH    ((const char *)0x07A0)

#define SIG_OK      (1u << COP_SIG_RX_OK)
#define SIG_BAD     (1u << COP_SIG_RX_BAD)
#define SIG_ACK     (1u << COP_SIG_RX_ACK)
#define SIG_CV      (1u << COP_SIG_CV)
#define SIG_GAP     (1u << COP_SIG_RX_GAP)

/* Thread 0 counts bytes that come where the drive's answer should be, and skips them: R6, and R7 = the last. */
#define STRAYS 0x0016u

#define DIR_ENTRY   23u

static uint8_t  is_open;
static uint8_t  old_border, old_sioctl;
static uint8_t  unit, divisor;
static uint8_t  tries;
#ifdef FIFO_TEST
static uint8_t  deaf;               /* 1: send_command() doesn't start the copper */
static uint8_t  lead = 8;           /* COMMAND before the first byte, in units of 2 scanlines */
#else
#define deaf 0
#define lead 8                      /* 1 ms: AspeQt and RespeQt drop what comes before they see COMMAND */
#endif
static uint8_t  par[5];             /* a thread's parameters */

/* the sector on its way */
static uint8_t  rx_busy;
static uint16_t rx_sector;
static uint8_t  rx_buffer;

/* the file */
static uint8_t  spartados;          /* 1: sector maps, 0: links in the sectors */
static uint8_t  dd;                 /* 256-byte sectors */
static uint8_t  long_boot;          /* sectors 1 to 3 have 256 bytes, too: mostly they have 128 */
static uint8_t  long_links;         /* MyDOS: 16-bit links without a file number */
static uint8_t  file_number;        /* 0xFF: not known yet */
static uint16_t next_sector;        /* the one after the last one ordered, 0 = no more */
static uint8_t  cur;                /* the buffer with the bytes at the current position */
static uint16_t cur_sector;         /* the sector in it */
static uint16_t offset, avail;      /* in that buffer */
static uint32_t position;
static uint16_t root;               /* the main directory: its sector map, or its first sector */
static uint16_t first_map;
static uint16_t map_index;
#ifdef FIFO_TEST
static uint8_t  map[256];
#else
#define map (pattern_buffer + 768)          /* not needed at the same time as os_answer */
#endif
static uint8_t  entry[DIR_ENTRY];
static char     name[11];           /* the part of the path that is looked up; '?' = any character */

/* why it can't be used */
static uint8_t  problem;
#define PROBLEM_NAME    1u          /* name[] isn't there */
#define PROBLEM_BYTES   2u          /* other bytes than the DOS reads */
#define PROBLEM_READ    3u          /* rx_sector can't be read */
#define PROBLEM_LINK    4u          /* rx_sector isn't part of the file */

/* the conversion */
static uint8_t  cv_busy, cv_shift, cv_adpcm;
static uint16_t cv_entry, cv_dest, cv_in;

static const uint16_t buffers[2] = { COP_BUFFER0, COP_BUFFER1 };

/* ------------------------------------------------------------------ the copper */

static void pause_frames(uint8_t n)
{
    uint8_t t;
    while (n--) {
        t = PEEK(RTCLOK);
        while (PEEK(RTCLOK) == t) { }
    }
}

/* Wait for one of the signals in mask, and clear those that came. 0: none in this many frames. */
static uint8_t wait_signal(uint8_t mask, uint8_t frames)
{
    uint8_t s, now, t = PEEK(RTCLOK);
    for (;;) {
        s = PEEK(REG_CSIG) & mask;
        if (s) {
            POKE(REG_CSIG, s);
            return s;
        }
        now = PEEK(RTCLOK);
        if (now != t) {
            t = now;
            if (--frames == 0u) return 0;
        }
    }
}

/* Start a thread with n parameters from par[]. */
static void start_thread(uint8_t thread, uint16_t address, uint8_t n)
{
    uint8_t i;
    while (PEEK(REG_CCTRL) & CCTRL_LATCH) { }
    POKE(REG_CADDRL, address & 0xFFu);
    POKE(REG_CADDRH, address >> 8);
    POKE(REG_CBASE, 0);
    for (i = 0; i < n; i++) POKE(REG_CPARAM, par[i]);
    POKE(REG_CSTART, thread);
}

/* Thread 1 converts [cv_dest...] from the current buffer. n = 256 is given as 0. */
static void start_cv(uint16_t address, uint16_t n)
{
    uint16_t a;
    a = buffers[cur] + offset;
    par[0] = (uint8_t)a;
    par[1] = (uint8_t)(a >> 8);
    par[2] = (uint8_t)n;
    a = cv_in >> cv_shift;
    if (cv_adpcm) a >>= 1;
    a += cv_dest;
    par[3] = (uint8_t)a;
    par[4] = (uint8_t)(a >> 8);
    start_thread(1, address, 5);
    cv_busy = 1;
}

static uint8_t wait_cv(void)
{
    if (!cv_busy) return 0;
    cv_busy = 0;
    return wait_signal(SIG_CV, 50) == 0u;
}

static void ram_address(uint16_t a)
{
    POKE(REG_RAMADDRL, a & 0xFFu);
    POKE(REG_RAMADDRH, a >> 8);
}

/* Copy from sample RAM. Only while thread 1 is stopped, as it uses RAMADDR, too. Thread 0 may run. */
static void ram_read(uint16_t a, uint8_t *to, uint8_t n)
{
    ram_address(a);
    do *to++ = PEEK(REG_RAMDATAINC); while (--n);
}

/* CAPABILITY2 has all of these bits */
static uint8_t capable(uint8_t bits)
{
    uint8_t ok;
    POKE(REG_CFGUNLOCK, 0x3F);
    /* RESTRICT bit 7 is 0 on a core with CAPABILITY2 */
    ok = PEEK(REG_CFGID) == 1u && !(PEEK(REG_CFG_RESTRICT) & 0x80u)
         && (PEEK(REG_CAPABILITY2) & bits) == bits;
    if (ok && bits == CAP2_NEEDED) {    /* fifo_open() only: later they are the loader's own */
        old_border = PEEK(REG_SIOBORDER) & 0x3Fu;
        old_sioctl = PEEK(REG_SIOCTL);
    }
    POKE(REG_CFGUNLOCK, 0x00);
    return ok;
}

uint8_t copper_can_play(void)
{
    return capable(CAP2_PLAYER);
}

static void copper_on(void)
{
    uint16_t i;
    POKE(REG_CCTRL, CCTRL_STOPALL);
    POKE(REG_RAMADDRL, COP_ORG & 0xFFu);
    POKE(REG_RAMADDRH, COP_ORG >> 8);
    for (i = 0; i < COP_SIZE; i++) POKE(REG_RAMDATAINC, cop_code[i]);
    POKE(REG_RAMADDRL, STRAYS & 0xFFu);
    POKE(REG_RAMADDRH, STRAYS >> 8);
    POKE(REG_RAMDATAINC, 0);
    POKE(REG_CSIG, 0xFF);
    POKE(REG_CTICKL, 1);                /* a tick each ms, for the gap */
    POKE(REG_CTICKH, 0);
    POKE(REG_CCTRL, CCTRL_RUN | CCTRL_MS);
}

/* ------------------------------------------------------------------ the serial port */

/* All of the speed set-up is here and in serial_off(). A faster or externally clocked source needs
 * other values here (SIOCTL and SIODIV for the FIFO's FAST mode), and the SKCTL values below. */
#define SKCTL_SEND    0x23u
#define SKCTL_RECEIVE 0x13u

static void serial_on(void)
{
    POKE(REG_CFGUNLOCK, 0x3F);
    POKE(REG_SIOCTL, SIOCTL_LEVEL);     /* the copper waits on LEVEL ($D20B) */
    POKE(REG_AUDC3, 0);
    POKE(REG_AUDC4, 0);
    POKE(REG_AUDF3, divisor);
    POKE(REG_AUDF4, 0);
    POKE(REG_AUDCTL, 0x28);
    POKE(REG_SKCTL, SKCTL_RECEIVE);
    POKE(REG_CFGUNLOCK, 0x80u | 0x3Fu); /* close the window; FIFO on for every divisor up to 62 */
}

static void serial_off(void)
{
    POKE(REG_CFGUNLOCK, 0x3F);
    POKE(REG_SIOCTL, old_sioctl);
    POKE(REG_CFGUNLOCK, 0x00);          /* close the window and empty the FIFO */
    POKE(REG_CFGUNLOCK, 0x80u | old_border);
    POKE(REG_AUDCTL, 0);
    POKE(REG_SKCTL, PEEK(SSKCTL));
    POKE(REG_POKEY_IRQEN, PEEK(POKMSK));
}

/* wait n * 2 scanlines */
static void lines(uint8_t n)
{
    uint8_t v;
    while (n--) {
        v = PEEK(VCOUNT);
        while (PEEK(VCOUNT) == v) { }
    }
}

/* Wait until an IRQST bit goes low, but not for ever. */
static void wait_irqst(uint8_t bit)
{
    uint16_t n = 2000;
    while ((PEEK(REG_IRQST) & bit) && --n) { }
}

/* The copper starts to listen when the frame is out: whatever the FIFO got before that isn't an answer.
 * A drive doesn't answer until COMMAND ends. */
static void send_command(uint8_t command, uint16_t aux)
{
    static uint8_t frame[5];
    uint8_t i;
    uint16_t sum = 0;

    frame[0] = 0x30u + unit;
    frame[1] = command;
    frame[2] = (uint8_t)aux;
    frame[3] = (uint8_t)(aux >> 8);
    for (i = 0; i < 4u; i++) {
        sum += frame[i];
        if (sum > 255u) sum -= 255u;
    }
    frame[4] = (uint8_t)sum;

    SEI();                              /* the serial IRQs are polled here */
    POKE(PBCTL, 0x34);                  /* COMMAND */
    lines(lead);
    POKE(REG_SKCTL, SKCTL_SEND);
    for (i = 0; i < 5u; i++) {
        POKE(REG_POKEY_IRQEN, 0x00);
        POKE(REG_POKEY_IRQEN, 0x10);
        POKE(REG_SEROUT, frame[i]);
        wait_irqst(0x10);
    }
    wait_irqst(0x08);                   /* the last bit is out */
    POKE(REG_SKCTL, SKCTL_RECEIVE);
    lines(4);
    POKE(REG_CFGUNLOCK, 0x00);          /* empty the FIFO */
    POKE(REG_CSIG, SIG_OK | SIG_BAD | SIG_ACK | SIG_GAP);
    if (!deaf) start_thread(0, COP_RX_SECTOR, 5);
    lines(2);
    POKE(PBCTL, 0x3C);
    POKE(REG_POKEY_IRQEN, PEEK(POKMSK) & 0xC7u);
    CLI();
}

/* What the OS reads goes here. There is room for 512 bytes, as a hard disk may send a whole sector whatever the
 * length in the DCB. */
#ifdef FIFO_TEST
static uint8_t os_answer[512];
#else
#define os_answer (pattern_buffer + 512)    /* the first 256 bytes are fifo_open()'s check[] */
#endif

/* A command to the drive through the OS, before the copper takes the port. Returns 1 if it worked. */
static uint8_t os_command(uint8_t command, uint8_t n, uint8_t aux)
{
    DCB[0] = 0x31;
    DCB[1] = unit;
    DCB[2] = command;
    DCB[3] = 0x40;
    DCB[4] = (uint8_t)((uint16_t)os_answer & 0xFFu);
    DCB[5] = (uint8_t)((uint16_t)os_answer >> 8);
    DCB[6] = 3;
    DCB[8] = n;
    DCB[9] = 0;
    DCB[10] = aux;
    DCB[11] = 0;
    __asm__("jsr $E459");
    return DCB[3] == 1u;
}

/* ------------------------------------------------------------------ sectors */

static uint8_t is_long(uint16_t sector)
{
    return dd && (sector > 3u || long_boot);
}

/* RespeQt misses a command that comes too soon after its last answer: it doesn't look at COMMAND until Linux
 * tells it that the answer is out, and then a COMMAND that is low already isn't a new one. How long that takes
 * depends on the PC (this is from the source of AspeQt, which RespeQt comes from), so the gap grows when a command isn't heard. The copper times it. */
#define GAP_FIRST   2u              /* ms */
#define GAP_STEP    2u
#define GAP_MOST    20u
static uint8_t gap;
static uint8_t gap_runs;

static void order(void)
{
    uint16_t a = buffers[rx_buffer];
    if (gap_runs) wait_signal(SIG_GAP, 4);
    gap_runs = 0;
    par[0] = (uint8_t)a;
    par[1] = (uint8_t)(a >> 8);
    par[2] = is_long(rx_sector) ? 16u : 8u;
    par[3] = is_long(rx_sector) ? 0u : 128u;
    par[4] = gap + 1u;                  /* the first tick can come at once */
    send_command(0x52, rx_sector);
}

/* Order a sector into a buffer. Thread 1 must be done with it. */
static void rx_start(uint16_t sector, uint8_t buffer)
{
    rx_sector = sector;
    rx_buffer = buffer;
    rx_busy = 1;
    order();
}

/* What went wrong at the last try. */
static uint16_t sectors;            /* so far */
static uint8_t retries[4];          /* so far, by failure, */
#define RETRIES_KEPT 8u
static uint16_t retry_at[RETRIES_KEPT]; /* and the sectors of the first of them */
static uint8_t retry_count;
static uint8_t failure;
static uint8_t extra;               /* bytes that came after bad data, */
static uint8_t tail[4];             /* and the first of them */
#define FAIL_NO_ACK     0u
#define FAIL_NAK        1u
#define FAIL_NO_DATA    2u
#define FAIL_BAD_DATA   3u

static uint8_t rx_finish(void)
{
    uint8_t n, s;
    rx_busy = 0;
    for (n = tries; ; ) {
        s = wait_signal(SIG_ACK | SIG_BAD, 8);
        failure = s ? FAIL_NAK : FAIL_NO_ACK;
        if (s & SIG_ACK) {
            if (!(s & SIG_BAD)) s = wait_signal(SIG_OK | SIG_BAD, 250);
            if (s & SIG_OK) {
                ++sectors;
                gap_runs = 1;
                return 0;
            }
            failure = s ? FAIL_BAD_DATA : FAIL_NO_DATA;
        }
        while (PEEK(REG_CCTRL) & CCTRL_LATCH) { }
        POKE(REG_CKILL, 1);
        /* Let the rest of a bad answer pass. RespeQt needs longer when it doesn't answer at all: it is at
         * another speed then, waits 0.5 s for the end of each command, and changes after two of them. But if
         * the drive has been answering, it has just missed this command: the first retry can be quick. */
        pause_frames(failure != FAIL_NO_ACK ? 10 : sectors && n == tries ? 2 : 28);
        extra = PEEK(REG_LEVEL);
        if (failure == FAIL_BAD_DATA && extra == 128u && !is_long(rx_sector)) dd = long_boot = 1;
        if (--n == 0u) {
            for (s = 0; s < 4u; s++) tail[s] = PEEK(REG_SERIN);
            problem = PROBLEM_READ;
            return 1;
        }
        ++retries[failure];
        if (failure == FAIL_NO_ACK && sectors && gap < GAP_MOST) gap += GAP_STEP;
        if (retry_count < RETRIES_KEPT) retry_at[retry_count++] = rx_sector;
        order();
    }
}

/* Forget a sector that is on its way. */
static void rx_drop(void)
{
    uint8_t t = tries;
    if (!rx_busy) return;
    tries = 1;
    rx_finish();
    tries = t;
}

/* ------------------------------------------------------------------ the file's sectors */

static uint8_t load_map(uint16_t sector)
{
    if (sector == 0u) return 1;
    rx_start(sector, cur ^ 1u);
    if (rx_finish() || wait_cv()) return 1;
    ram_read(buffers[rx_buffer], map, dd ? 0u : 128u);
    map_index = 4;
    return 0;
}

/* next_sector = the next one of the sector map */
static uint8_t map_next(void)
{
    uint16_t m;
    next_sector = 0;
    if (map_index >= (dd ? 256u : 128u)) {
        m = map[0] | ((uint16_t)map[1] << 8);
        if (m == 0u) return 0;
        if (load_map(m)) return 1;
    }
    next_sector = map[map_index] | ((uint16_t)map[map_index + 1u] << 8);
    map_index += 2;
    return 0;
}

/* The next sector becomes the current one, and the one after it is ordered. */
static uint8_t advance(void)
{
    uint8_t link[3];

    if (!rx_busy) {
        if (next_sector == 0u || wait_cv()) return 1;
        rx_start(next_sector, cur ^ 1u);
    }
    if (rx_finish() || wait_cv()) return 1;
    cur = rx_buffer;
    cur_sector = rx_sector;
    offset = 0;
    avail = is_long(rx_sector) ? 256u : 128u;

    if (spartados) {
        if (map_next()) return 1;
    } else {
        avail -= 3u;
        ram_read(buffers[cur] + avail, link, 3);
        if (long_links) {
            next_sector = ((uint16_t)link[0] << 8) | link[1];
        } else {
            next_sector = ((uint16_t)(link[0] & 3u) << 8) | link[1];
            link[0] >>= 2;
            if (file_number == 0xFFu) file_number = link[0];
            if (link[0] != file_number) {           /* this isn't our file any more */
                problem = PROBLEM_LINK;
                return 1;
            }
        }
        if (!dd) link[2] &= 0x7Fu;
        if (link[2] > (uint8_t)avail) return 1;
        avail = link[2];
    }
    if (next_sector) rx_start(next_sector, cur ^ 1u);
    return 0;
}

static uint8_t open_map(uint16_t sector)
{
    rx_drop();
    first_map = sector;
    position = 0;
    avail = 0;
    return load_map(sector) || map_next();
}

static uint8_t seek_map(uint32_t to)
{
    uint16_t index = (uint16_t)(to >> (dd ? 8 : 7));
    uint8_t  per_map = dd ? 126u : 62u;

    if (open_map(first_map)) return 1;
    while (index >= per_map) {
        if (load_map(map[0] | ((uint16_t)map[1] << 8))) return 1;
        index -= per_map;
    }
    map_index = 4u + index * 2u;
    if (map_next() || advance()) return 1;
    offset = (uint8_t)to & (dd ? 0xFFu : 0x7Fu);
    avail -= offset;
    position = to;
    return 0;
}

/* n bytes (up to 256: 0) into the Atari's memory */
static uint8_t read_bytes(uint8_t *to, uint8_t n)
{
    uint16_t k, left = n ? n : 256u;
    while (left) {
        while (avail == 0u) if (advance()) return 1;
        k = left < avail ? left : avail;
        if (wait_cv()) return 1;
        ram_read(buffers[cur] + offset, to, (uint8_t)k);
        to += k;
        left -= k;
        offset += k;
        avail -= k;
        position += k;
    }
    return 0;
}

/* ------------------------------------------------------------------ finding the file */

static uint8_t is_separator(char c)
{
    return c == '>' || c == '\\' || c == '/';
}

/* The next part of a path as 11 characters in name[]. Returns what is behind it, or 0. */
static const char *next_name(const char *p)
{
    uint8_t i = 0, end = 8;
    char c;
    memset(name, ' ', 11);
    while (is_separator(*p)) ++p;
    if (p[0] == '.' && p[1] == '.') {               /* the folder above */
        name[0] = name[1] = '.';
        return p + 2;
    }
    for (;; ++p) {
        c = *p;
        if (c == '\0' || is_separator(c)) break;
        if (c == '.') {
            i = 8;
            end = 11;
        } else if (c == '*') {
            while (i < end) name[i++] = '?';
        } else {
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (i < end) name[i++] = c;
        }
    }
    while (is_separator(*p)) ++p;
    return p;
}

static uint8_t is_name(const uint8_t *p)
{
    uint8_t i;
    for (i = 0; i < 11u; i++) {
        if (name[i] != '?' && name[i] != p[i]) return 0;
    }
    return 1;
}

/* SpartaDOS: look for name[] in the directory whose sector map is at dir. 0 = not there */
static uint16_t find_sparta(uint16_t dir, uint8_t is_dir)
{
    uint32_t size, at;

    if (open_map(dir) || read_bytes(entry, DIR_ENTRY)) return 0;
    if (name[0] == '.') return entry[1] | ((uint16_t)entry[2] << 8);
    size = entry[3] | ((uint16_t)entry[4] << 8) | ((uint32_t)entry[5] << 16);
    for (at = DIR_ENTRY; at < size; at += DIR_ENTRY) {
        if (read_bytes(entry, DIR_ENTRY) || entry[0] == 0u) return 0;
        /* in use, not deleted, and a directory or not */
        if ((entry[0] & 0x38u) == (is_dir ? 0x28u : 0x08u) && is_name(entry + 6)) {
            return entry[1] | ((uint16_t)entry[2] << 8);
        }
    }
    return 0;
}

/* DOS 2 and MyDOS: the same, in the 8 sectors from dir on. Gives the first sector. */
static uint16_t find_dos2(uint16_t dir, uint8_t is_dir)
{
    uint8_t sector, i;

    for (sector = 0; sector < 8u; sector++) {
        rx_drop();
        rx_start(dir + sector, cur ^ 1u);
        if (rx_finish()) return 0;
        for (i = 0; i < 128u; i += 16u) {
            ram_read(buffers[rx_buffer] + i, entry, 16);
            if (entry[0] == 0u) return 0;
            /* $80 deleted, $40 a file, $10 a MyDOS directory */
            if ((entry[0] & 0xD0u) == (is_dir ? 0x10u : 0x40u) && is_name(entry + 5)) {
                long_links = entry[0] & 0x04u;      /* MyDOS: no file number in the links */
                return entry[3] | ((uint16_t)entry[4] << 8);
            }
        }
    }
    return 0;
}

/* Follow a path from the directory at dir, and open the file. */
static uint8_t open_path(uint16_t dir, const char *path)
{
    problem = 0;
    do {
        path = next_name(path);
        dir = spartados ? find_sparta(dir, *path) : find_dos2(dir, *path);
        if (dir == 0u) {
            if (!problem) problem = PROBLEM_NAME;
            return 1;
        }
    } while (*path);
    if (spartados) return open_map(dir);
    file_number = 0xFF;
    next_sector = dir;
    avail = 0;
    position = 0;
    return 0;
}

/* The first byte that differs: where, the DOS's, the copper's, and the copper's read again. And how many differ. */
static uint16_t wrong_at, wrong_sector, wrong_count;
static uint8_t  wrong[3];

static uint8_t same_bytes(const uint8_t *check, uint16_t len)
{
    uint16_t i;
    uint8_t b;
    wrong_count = 0;
    for (i = 0; i < len; i++) {
        if (read_bytes(&b, 1)) return 0;
        if (b == check[i]) continue;
        if (wrong_count++ == 0u) {
            wrong_at = i;
            wrong_sector = cur_sector;
            wrong[0] = check[i];
            wrong[1] = b;
            ram_read(buffers[cur] + offset - 1u, &wrong[2], 1);
        }
    }
    if (wrong_count == 0u) return 1;
    problem = PROBLEM_BYTES;
    return 0;
}

/* Open the file at path, and go to the position of bm. The sector numbers come from the disk itself,
 * so the bytes are compared with what the DOS reads before anything is loaded. */
static uint8_t try_path(const char *path, const CioBookmark *bm, const uint8_t *check, uint16_t len)
{
    return open_path(root, path)
           || (spartados ? seek_map(bm->byte_pos) : fifo_skip(bm->byte_pos))
           || !same_bytes(check, len);
}

static uint8_t find_file(const char *path, const CioBookmark *bm, const uint8_t *check, uint16_t len)
{

    if (PEEK(SDX_FLAG) == 'S') {
        /* The path is the one that the kernel used last. That is mostly the current directory, but it can
         * belong to another drive, so the main directory is next. */
        if (!is_separator(*path) && *SDX_PATH
            && strlen(SDX_PATH) + strlen(path) < sizeof(full) - 1u) {
            strcpy(full, SDX_PATH);
            strcat(full, ">");
            strcat(full, path);
            if (try_path(full, bm, check, len) == 0u) return 0;
            if (problem == PROBLEM_READ) return 1;
        }
        return try_path(path, bm, check, len);
    }

    if (spartados) return try_path(path, bm, check, len);

    /* DOS 2 and MyDOS: NOTE gave the sector and the byte in it */
    file_number = 0xFF;
    next_sector = bm->aux3 | ((uint16_t)bm->aux4 << 8);
    if (advance() || bm->aux5 > avail) return 1;
    offset = bm->aux5;
    avail -= offset;
    position = bm->byte_pos;
    return !same_bytes(check, len);
}

/* In a PC folder, go on where the DOS is. The DOS has just read the sector with the last byte of check[], and
 * a folder gives the same data again if it is asked for the last sector again. From there on the sectors are
 * read in order, each once. The directory isn't read: that would take all files back to their start, and the
 * DOS can have other files open, such as this program. */
#define FOLDER_BYTES 125u
static uint8_t go_on_in_folder(const CioBookmark *bm, const uint8_t *check, uint16_t len)
{
    uint16_t at  = (uint16_t)bm->byte_pos;      /* small: the patterns start after the header */
    uint16_t n   = (at + len - 1u) / FOLDER_BYTES;
    uint16_t pos = n * FOLDER_BYTES;

    problem = 0;
    long_links = 0;
    file_number = 0xFF;
    next_sector = 432u + n;                     /* the first sector is another, then they go on from 433 */
    avail = 0;
    position = pos;
    return !same_bytes(check + (pos - at), at + len - pos);
}

static const char *explain_read(char *to)
{
    static const char *const text[4] = { "no answer", "answer", "no data", "bad data" };
    uint8_t b[2];
    uint8_t n = sprintf(to, "D%u sector %u: %s", unit, rx_sector, text[failure]);
    if (failure == FAIL_NAK || failure == FAIL_BAD_DATA) {
        /* what is in the buffer: 'N' = $4E, 'E' = $45, or the data; then what was left in the FIFO */
        ram_read(buffers[rx_buffer], b, 2);
        n += sprintf(to + n, " %02X%02X+%u:%02X%02X%02X%02X", b[0], b[1], extra, tail[0], tail[1], tail[2], tail[3]);
    }
    ram_read(STRAYS, b, 2);
    if (b[0]) n += sprintf(to + n, "\n%u stray bytes, last %02X", b[0], b[1]);
    sprintf(to + n, ", divisor %u", divisor);
    return reason;
}

/* The first sector, at the drive's speed or else at the normal one. */
static uint8_t first_sector(void)
{
    tries = 6;
    rx_start(1, 1);
    if (!rx_finish()) return 0;
    if (divisor == 0x28u) return 1;
    explain_read(reason);
    printf("SIO FIFO: %s\n", reason);
    divisor = 0x28;
    serial_on();
    rx_start(1, 1);
    return rx_finish();
}

/* A message for the last problem */
static const char *explain(void)
{
    uint8_t n = sprintf(reason, "%s disk,\n", spartados ? "SpartaDOS" : "DOS 2 or MyDOS");
    char   *to = reason + n;
    switch (problem) {
    case PROBLEM_NAME:
        sprintf(to, "no \"%.11s\" in its folder", name);
        break;
    case PROBLEM_BYTES:
        sprintf(to, "%u other bytes from +%u (sector %u):\nDOS %02X, FIFO %02X, again %02X", wrong_count,
                wrong_at, wrong_sector, wrong[0], wrong[1], wrong[2]);
        break;
    case PROBLEM_READ:
        explain_read(to);
        break;
    default:
        sprintf(to, "the file's sectors end (sector %u)", rx_sector);
    }
    return reason;
}

const char *fifo_open(const char *filename, const CioBookmark *bm, const uint8_t *check, uint16_t len)
{
    uint8_t t;
    is_open = 0;
    fifo_in_folder = 0;
    if (!capable(CAP2_NEEDED)) return "core without FIFO or copper";

    if ((filename[0] | 0x20) != 'd') return "not a D: file";
    unit = 1;
    ++filename;
    if (*filename >= '1' && *filename <= '9') {
        unit = *filename++ - '0';
    }
    if (*filename++ != ':') return "not a D: file";

    /* the drive's speed, and its sector size (SpartaDOS disks have that on the disk too) */
    for (tries = 3; !os_command(0x53, 4, 0); ) {
        if (--tries == 0u) {
            sprintf(reason, "D%u: isn't an SIO drive, or doesn't\nanswer (status %u)", unit, DCB[3]);
            return reason;
        }
        pause_frames(28);               /* RespeQt can still be at another speed */
    }
    /* A hard disk on the parallel bus, such as an IDE Plus, answers the same call, but at once. A serial drive
     * needs more than 1 ms, as COMMAND alone takes most of that. */
    while (PEEK(VCOUNT) != 0u) { }
    t = PEEK(RTCLOK);
    os_command(0x53, 4, 0);
    if (PEEK(VCOUNT) < 8u && PEEK(RTCLOK) == t && DCB[3] == 1u) {
        sprintf(reason, "D%u: isn't a serial drive", unit);
        return reason;
    }
    dd = (os_answer[0] & 0x20u) != 0u;
    divisor = 0x28;
    if (os_command(0x3F, 1, 0) && os_answer[0] < 0x28u) divisor = os_answer[0];

    is_open = 1;
    rx_busy = 0;
    cv_busy = 0;
    cur = 0;
    avail = 0;
    spartados = 0;
    long_boot = 0;
    sectors = 0;
    gap = GAP_FIRST;
    gap_runs = 0;
    memset(retries, 0, sizeof retries);
    retry_count = 0;
    copper_on();
    serial_on();

    if (first_sector()) goto no_answer;
    tries = 4;
    ram_read(buffers[1], map, 128);
    if (map[7] == 0x80u) {
        spartados = 1;
        if (map[31] != 0x80u && map[31] != 0x00u) {
            fifo_close();
            return "sector size";
        }
        dd = map[31] == 0u;
        root = map[9] | ((uint16_t)map[10] << 8);
    } else {
        rx_start(360, 1);
        if (rx_finish()) goto no_answer;
        ram_read(buffers[1], map, 128);
        /* A PC folder that AspeQt or RespeQt shows as a disk: nothing is in use, though there are files. It
         * keeps one place in each file, and gives the data there for almost any sector number. So the
         * DOS, which reads the patterns later, can lose its place when the copper reads the file. The loader
         * then reads the patterns itself, or uses the DOS for all. */
        if (map[3] == 0u && map[4] == 0u && map[10] == 0x7Fu && map[11] == 0xFFu) {
            fifo_in_folder = 1;
            if (go_on_in_folder(bm, check, len)) goto no_file;
            tries = 10;
            return 0;
        }
        long_links = map[0] != 2u;
        root = 361;
    }

    if (find_file(filename, bm, check, len)) {
        const char *why;
no_file:
        why = explain();
        fifo_close();
        return why;
    }
    tries = 10;
    return 0;

no_answer:
    explain_read(reason);
    fifo_close();
    return reason;
}

/* ------------------------------------------------------------------ loading */

uint16_t fifo_ram_base(void)
{
    return COP_SAMPLES;
}

#ifndef FIFO_TEST
uint8_t fifo_patterns(const uint8_t *check, uint16_t stage)
{
    uint8_t  i, portb;
    uint8_t *to;
    uint16_t n, k;

    for (i = 0; i < mod.banks; i++) {
        portb = mod.pattern_portb[i];
        to = mod.pattern_bank_addr[i];
        n = i + 1u == mod.banks ? (((uint16_t)mod.pattern_data_size - 1u) & 0x0FFFu) + 1u : 0x1000u;
        if (i == 0u) {
            if (portb == 0xFFu) pokeymax_write_ram(stage, check, 256);
            else memcpy_banked(to, (uint8_t *)check, 256, portb, PEEK(PORTB), 0x40);
            to += 256;
            n -= 256u;
        }
        if (portb == 0xFFu) {
            if (fifo_begin(stage + (i ? (uint16_t)i << 12 : 256u), 0, 0) || fifo_convert(n) || fifo_end()) return 1;
            continue;
        }
        while (n) {
            while (avail == 0u) if (advance()) return 1;
            k = n < avail ? n : avail;
            if (wait_cv()) return 1;
            ram_address(buffers[cur] + offset);
            ram_to_bank(to, (uint8_t)k, portb);
            to += k;
            n -= k;
            offset += k;
            avail -= k;
            position += k;
        }
    }
    return 0;
}
#endif

uint8_t fifo_divisor(void)
{
    return divisor;
}

uint8_t fifo_skip(uint32_t n)
{
    uint16_t k;
    if (n == 0u) return 0;
    if (spartados && n >= 1024u) return wait_cv() || seek_map(position + n);
    while (n) {
        while (avail == 0u) if (advance()) return 1;
        k = n < (uint32_t)avail ? (uint16_t)n : avail;
        n -= k;
        offset += k;
        avail -= k;
        position += k;
    }
    return 0;
}

uint8_t fifo_begin(uint16_t dest, uint8_t ds_shift, uint8_t adpcm)
{
    if (wait_cv()) return 1;
    cv_dest = dest;
    cv_in = 0;
    cv_shift = ds_shift;
    cv_adpcm = adpcm;
    cv_entry = adpcm ? COP_CV_ADPCM : ds_shift ? COP_CV_PCM : COP_CV_COPY;
    par[0] = 1u << ds_shift;
    start_thread(1, COP_CV_INIT, 1);
    cv_busy = 1;
    return 0;
}

uint8_t fifo_convert(uint16_t n)
{
    uint16_t k;
    while (n) {
        while (avail == 0u) if (advance()) return 1;
        k = n < avail ? n : avail;
        if (wait_cv()) return 1;
        start_cv(cv_entry, k);
        cv_in += k;
        n -= k;
        offset += k;
        avail -= k;
        position += k;
    }
    return 0;
}

uint8_t fifo_end(void)
{
    if (wait_cv()) return 1;
    if (cv_adpcm) {
        start_cv(COP_CV_FLUSH, 0);
        return wait_cv();
    }
    return 0;
}

uint16_t fifo_written(void)
{
    uint16_t n = cv_in >> cv_shift;
    return cv_adpcm ? (n >> 1) + (n & 1u) : n;
}

void fifo_close(void)
{
    uint8_t i;
    if (!is_open) return;
    is_open = 0;
    wait_cv();
    rx_drop();
    POKE(REG_CCTRL, CCTRL_STOPALL);
    POKE(REG_CTICKL, 0);                /* the usual tick */
    POKE(REG_CTICKH, 0);
    ram_read(STRAYS, tail, 2);
    printf("SIO FIFO: %u sectors, gap %u ms,\n %u stray bytes\nRetries: %u no answer, %u refused,\n %u no data, %u bad data\n",
           sectors, gap, tail[0], retries[0], retries[1], retries[2], retries[3]);
    if (retry_count) {
        printf(" at");
        for (i = 0; i < retry_count; i++) printf(" %u", retry_at[i]);
        printf("\n");
    }
    serial_off();
}
