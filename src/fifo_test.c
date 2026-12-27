/*
 * fifo_test.c - FIFOTEST.XEX: reads sector 1 of a disk through PokeyMAX's SIO FIFO in four ways, and
 * compares each with what the OS reads. Nothing is written to the disk.
 *
 *   FIFOTEST D4:       (or FIFOTEST D4: 3 for another POKEY divisor than the drive's own)
 *
 *   A  the 6502 alone; it takes the bytes when all of them are in the FIFO
 *   B  the 6502 alone; it takes each byte as it comes
 *   C  the copper, while the 6502 stays off PokeyMAX's registers
 *
 * and then looks at the two registers that the copper uses:
 *
 *   K  the copper copies LEVEL to sample RAM all the time, with the FIFO empty: always 0
 *   L  the same while the bytes come: it may only grow by 1
 *   M  the same when all of them are there: always 131
 *   Q  the copper takes the bytes when all of them are there
 *   R  the copper takes 64 bytes while others still come
 *
 *   FIFOTEST D4: S     counts the commands that the drive doesn't answer, 200 for each combination of
 *                      how long COMMAND is low before the first byte, and how long after the last answer
 */

#define FIFO_TEST
#include "fifo_sio.c"
#include "fifotest_cop.h"
#include <stdlib.h>

#define TRIES  6u
#define ANSWER 131u                 /* ACK, COMPLETE, 128 bytes, checksum */
#define ROOM   200u

static uint8_t got[ROOM];
static uint8_t os[ANSWER];

/* How the bytes differ from the OS's: the first place, and 6 of each from there. Returns 1 if they don't. */
static uint8_t compare(const uint8_t *a, const uint8_t *b, uint8_t n, char *to)
{
    uint8_t i, k;
    for (i = 0; i < n && a[i] == b[i]; i++) { }
    if (i == n) return 1;
    to += sprintf(to, "at %u: ", i);
    for (k = i; k < n && k < i + 6u; k++) to += sprintf(to, "%02X", a[k]);
    to += sprintf(to, " not ");
    for (k = i; k < n && k < i + 6u; k++) to += sprintf(to, "%02X", b[k]);
    return 0;
}

static void clear_strays(void)
{
    POKE(REG_RAMADDRL, STRAYS & 0xFFu);
    POKE(REG_RAMADDRH, STRAYS >> 8);
    POKE(REG_RAMDATA, 0);
}

static void test(char mode)
{
    static char line[60], bad[60];     /* of the last try that failed */
    uint8_t n, good = 0, level = 0, count, strays, s, t, ok;

    bad[0] = '\0';
    deaf = mode < 'C';
    for (n = 0; n < TRIES; n++) {
        clear_strays();
        memset(got, 0, ROOM);
        rx_sector = 1;
        rx_buffer = 1;
        order();
        strays = s = 0;
        if (mode == 'B') {
            count = 0;
            for (t = PEEK(RTCLOK); (uint8_t)(PEEK(RTCLOK) - t) < 12u; ) {
                if (PEEK(REG_LEVEL)) {
                    s = PEEK(REG_SERIN);
                    if (count < ROOM) got[count++] = s;
                }
            }
            level = PEEK(REG_LEVEL);
        } else {
            pause_frames(12);
            level = PEEK(REG_LEVEL);
            count = level;
        }
        if (deaf) {
            if (mode == 'A') for (t = 0; t < count && t < ROOM; t++) got[t] = PEEK(REG_SERIN);
            ok = compare(got, os, ANSWER, line) && count == ANSWER;
        } else {
            if (mode == 'C') s = PEEK(REG_CSIG);
            while (PEEK(REG_CCTRL) & CCTRL_LATCH) { }
            POKE(REG_CKILL, 1);
            pause_frames(1);
            ram_read(COP_BUFFER1, got, ANSWER - 2u);
            ram_read(STRAYS, &strays, 1);
            ok = compare(got, os + 2, ANSWER - 2u, line) && level == 0u && strays == 0u;
        }
        if (ok) {
            ++good;
        } else {
            strcpy(bad, compare(got, deaf ? os : os + 2, deaf ? ANSWER : ANSWER - 2u, line) ? "bytes right" : line);
            if (deaf) sprintf(line, "%u bytes", count);
            else sprintf(line, "%u left, %u strays, signals %02X", level, strays, s & 7u);
        }
    }
    printf("%c: %u of %u good\n", mode, good, TRIES);
    if (good < TRIES) printf(" %s\n %s\n", line, bad);
}

/* Start one of our own copper programs. The bytes go to LOG. */
#define LOG      0x1000u
#define LOG_SIZE 0x4000u

static void start_test(uint16_t address, uint8_t n)
{
    POKE(REG_CSIG, 0xFF);
    POKE(REG_CADDRL, address & 0xFFu);
    POKE(REG_CADDRH, address >> 8);
    POKE(REG_CBASE, 0);
    POKE(REG_CPARAM, n);
    POKE(REG_CSTART, 0);
}

/* The pointer R14,R15, which only the copper's own memory has. Before the start. */
static void set_pointer(uint16_t to)
{
    POKE(REG_RAMADDRL, 0x1Eu);
    POKE(REG_RAMADDRH, 0);
    POKE(REG_RAMDATAINC, to & 0xFFu);
    POKE(REG_RAMDATAINC, to >> 8);
}

static void order_deaf(void)
{
    deaf = 1;
    rx_sector = 1;
    rx_buffer = 1;
    order();
}

static void stop_test(void)
{
    while (PEEK(REG_CCTRL) & CCTRL_LATCH) { }
    POKE(REG_CKILL, 1);
    pause_frames(1);
}

/* Log LEVEL. K: the FIFO is empty and the line quiet. L: while sector 1 comes. M: all of it is there, and the
 * line is quiet again. Each wrong value: how many samples after the first (about 0.8 us each), the right
 * level, the value. */
#define SHOWN 8u

static void test_level(char mode)
{
    static uint16_t at[SHOWN];
    static uint8_t was[SHOWN], got_level[SHOWN];
    uint8_t n, v, last = 0, high = 0, runs = mode == 'L' ? 4u : 1u;
    uint16_t i, bad = 0;

    for (n = 0; n < runs; n++) {
        set_pointer(LOG);
        POKE(REG_CFGUNLOCK, 0x00);          /* empty the FIFO */
        if (mode != 'K') order_deaf();
        if (mode == 'M') pause_frames(12);
        last = mode == 'M' ? PEEK(REG_LEVEL) : 0u;
        start_test(mode == 'K' ? TEST_LOG_NOW : TEST_LOG_LEVEL, 0);
        pause_frames(12);
        stop_test();
        for (i = 0; i < LOG_SIZE; i++) {
            POKE(REG_RAMADDRL, i & 0xFFu);
            POKE(REG_RAMADDRH, (LOG >> 8) + (i >> 8));
            v = PEEK(REG_RAMDATA);
            if (v == last) continue;
            if (mode == 'L' && v == (uint8_t)(last + 1u)) {
                last = v;
                continue;
            }
            if (bad < SHOWN) {
                at[bad] = i;
                was[bad] = last;
                got_level[bad] = v;
            }
            if (v > high) high = v;
            ++bad;
        }
    }
    printf("%c: %u wrong, end %u, highest %02X\n", mode, bad, last, high);
    for (n = 0; n < SHOWN && n < bad; n++) {
        printf(" %04X:%02X-%02X", at[n], was[n], got_level[n]);
        if ((n & 1u) || n + 1u == bad) printf("\n");
    }
}

static void test_take(char mode)
{
    static char line[60], bad[60];
    uint8_t n, good = 0, left, last = 0;
    uint8_t bytes = mode == 'Q' ? ANSWER : 64u;

    bad[0] = '\0';
    for (n = 0; n < TRIES; n++) {
        set_pointer(LOG);
        order_deaf();
        if (mode == 'Q') pause_frames(12);
        start_test(mode == 'Q' ? TEST_TAKE : TEST_TAKE_64, bytes);
        pause_frames(12);
        left = PEEK(REG_LEVEL);
        stop_test();
        ram_read(LOG, got, bytes);
        if (compare(got, os, bytes, line) && left == (uint8_t)(ANSWER - bytes)) {
            ++good;
        } else {
            strcpy(bad, line);
            last = left;
        }
    }
    printf("%c: %u of %u good\n", mode, good, TRIES);
    if (good < TRIES) printf(" %u left, %s\n", last, bad);
}

#define COMMANDS 200u
static void test_commands(void)
{
    static const uint8_t leads[3] = { 8, 16, 40 };      /* 1, 2 and 5 ms, in units of 128 us */
    uint8_t combination, n, level, t, none, part, last;

    printf("%u commands, COMMAND low for a time\nbefore the first byte, and a gap after\nthe last answer. 1 minute.\n", COMMANDS);
    for (combination = 0; combination < 6u; combination++) {
        lead = leads[combination >> 1];
        none = part = last = 0;
        for (n = 0; n < COMMANDS; n++) {
            order_deaf();
            t = PEEK(RTCLOK);
            do {
                level = PEEK(REG_LEVEL);
            } while (level < ANSWER && (uint8_t)(PEEK(RTCLOK) - t) < 12u);
            if (level == 0u) ++none;
            else if (level < ANSWER) {
                ++part;
                last = level;
            }
            if (level < ANSWER) pause_frames(28);
            else if (combination & 1u) lines(156);
        }
        printf("S: low %u ms, gap %u ms: %u unheard", (lead + 1u) >> 3, combination & 1u ? 20u : 0u, none);
        if (part) printf(", %u cut (%u)", part, last);
        printf("\n");
    }
    lead = 16;
}

int main(int argc, char *argv[])
{
    uint8_t i, high;
    uint16_t sum = 0;
    const char *arg = argc > 1 ? argv[1] : "D1:";

    if ((arg[0] | 0x20) != 'd') {
        printf("FIFOTEST D4:   reads sector 1\n");
        return 1;
    }
    unit = arg[1] >= '1' && arg[1] <= '9' ? arg[1] - '0' : 1;
    if (!has_fifo()) {
        printf("This core has no FIFO or copper.\n");
        return 1;
    }
    divisor = 0x28;
    if (os_command(0x3F, 1, 0) && map[0] < 0x28u) divisor = map[0];
    high = divisor;
    if (!os_command(0x52, 128, 1)) {
        printf("The OS can't read D%u: (status %u)\n", unit, DCB[3]);
        return 1;
    }
    os[0] = 'A';
    os[1] = 'C';
    for (i = 0; i < 128u; i++) {
        os[i + 2u] = map[i];
        sum += map[i];
        if (sum > 255u) sum -= 255u;
    }
    os[130] = (uint8_t)sum;
    if (argc > 2 && argv[2][0] <= '9') divisor = (uint8_t)atoi(argv[2]);

    printf("FIFOTEST 4: D%u: divisor %u of %u, %u\n", unit, divisor, high, old_border);
    printf("Boot %02X%02X%02X%02X%02X%02X%02X%02X, sum %02X\n", map[0], map[1], map[2], map[3], map[4], map[5], map[6], map[7], os[130]);
    copper_on();
    serial_on();
    if (argc > 2 && argv[2][0] > '9') {
        test_commands();
        POKE(REG_CCTRL, CCTRL_STOPALL);
        serial_off();
        return 0;
    }
    test('A');
    test('B');
    test('C');
    for (sum = 0; sum < TEST_SIZE; sum++) {     /* no thread runs now */
        POKE(REG_RAMADDRL, (TEST_ORG + sum) & 0xFFu);
        POKE(REG_RAMADDRH, (TEST_ORG + sum) >> 8);
        POKE(REG_RAMDATA, test_code[sum]);
    }
    test_level('K');
    test_level('L');
    test_level('M');
    test_take('Q');
    test_take('R');
    POKE(REG_CCTRL, CCTRL_STOPALL);
    serial_off();
    return 0;
}
