/*
 * sdx_path.c — Put the current drive in front of a filename without one.
 *
 * SpartaDOS X keeps a drive at $0761 and a path at $07A0, but those are the kernel's own: after
 * "X D2:MODPLAY.XEX" they can be the ones of the program, not the current ones. So the drive comes from the DOS's
 * routine for command line parameters, through cc65's _getdefdev(). A name without a path is then
 * relative to the current directory of that drive, which the DOS knows itself.
 */

#include <atari.h>
#include <stdint.h>
#include <string.h>
#include "sdx_path.h"

#ifdef __CC65__
/* only needed before the patterns are loaded: see cfg/load.cfg */
#pragma code-name("HIGHCODE")
#pragma rodata-name("HIGHRO")
#endif

#define SDX_FLAG  (*(volatile uint8_t *)0x0700)

void sdx_resolve_path(const char *filename, char *buf, uint8_t bufsize)
{
    const char *drive;

    /* "D:" is the current drive on SpartaDOS X. The FIFO loader needs its number. */
    if (SDX_FLAG == 'S' && (filename[0] | 0x20) == 'd' && filename[1] == ':') filename += 2;

    if (strchr(filename, ':')) {
        strncpy(buf, filename, bufsize);
        buf[bufsize - 1] = 0;
        return;
    }

    /* _getdefdev() writes to the command line, so the name moves first */
    strncpy(buf + 3, filename, bufsize - 3u);
    buf[bufsize - 1] = 0;
    drive = _getdefdev();                       /* "D1:" */
    memcpy(buf, drive, 3);
}
