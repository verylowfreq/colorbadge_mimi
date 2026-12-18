#ifndef CRC32_H
#define CRC32_H

#include <stdint.h>

/* zlib/IEEE CRC-32 (same as Python zlib.crc32). Start with crc = 0, chain calls. */
uint32_t crc32_update(uint32_t crc, const void *data, uint32_t len);

#endif
