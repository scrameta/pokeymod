/*
 * fifo_test.c - FIFOTEST.XEX: reads sector 1 of a disk through PokeyMAX's SIO FIFO in four ways, and
 * compares each with what the OS reads. Nothing is written to the disk.
 *
 *   FIFOTEST D4:       (or FIFOTEST D4: 3 for another POKEY divisor than the drive's own)
 *
 *   A  the 6502 alone; it takes the bytes when all of them are in the FIFO
 *   B  the 6502 alone; it takes each byte as it comes
 *   C  the copper, while the 6502 stays off PokeyMAX's registers
 *   D  the copper, while the 6502 polls CSIG, as the MOD loader does
 */

#define FIFO_TEST
#include "fifo_sio.c"
#include <stdlib.h>

#define TRIES  8u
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
            if (mode == 'D') s = wait_signal(SIG_OK | SIG_BAD, 12);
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
    if (argc > 2) divisor = (uint8_t)atoi(argv[2]);

    printf("FIFOTEST 1: D%u: divisor %u, drive %u, border %u\n", unit, divisor, high, old_border);
    printf("Boot %02X%02X%02X%02X%02X%02X%02X%02X, sum %02X\n", map[0], map[1], map[2], map[3], map[4], map[5], map[6], map[7], os[130]);
    copper_on();
    serial_on();
    test('A');
    test('B');
    test('C');
    test('D');
    test('A');
    POKE(REG_CCTRL, CCTRL_STOPALL);
    serial_off();
    return 0;
}
