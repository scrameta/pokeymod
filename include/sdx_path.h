#ifndef SDX_PATH_H
#define SDX_PATH_H

#include <stdint.h>

/*
 * Put the current drive, as "Dn:", in front of a filename that has none (or "D:" on SpartaDOS X).
 * If filename already contains another ':', it's used as-is.
 * Result written to buf (max bufsize bytes including NUL).
 */
void sdx_resolve_path(const char *filename, char *buf, uint8_t bufsize);

#endif
