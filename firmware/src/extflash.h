/*
 * extflash.h - AT25SF321B (4MB SPI NOR) driver on the shared SPI1 (see spibus.h).
 * All calls are blocking and main-loop only.
 */
#ifndef EXTFLASH_H
#define EXTFLASH_H

#include <stdint.h>
#include <stdbool.h>

#define EXTFLASH_SIZE      0x400000u
#define EXTFLASH_PAGE      256u
#define EXTFLASH_SECTOR    0x1000u
#define EXTFLASH_BLOCK32   0x8000u
#define EXTFLASH_BLOCK64   0x10000u

/* Reads the JEDEC ID, clears block protection (BP/CMP) if set.
 * true if the ID matches FLASH_JEDEC_ID and the whole array is writable. */
bool extflash_init(uint32_t *jedec_out);
uint32_t extflash_read_jedec(void);

/* Deep Power-Down (B9h, ~1uA instead of ~13uA standby). No-op before a successful
 * extflash_init or when already asleep. Any later command wakes the chip first (ABh). */
void extflash_sleep(void);

void extflash_read(uint32_t addr, void *dst, uint32_t len);
bool extflash_program_page(uint32_t addr, const void *src, uint32_t len); /* within one page */
bool extflash_erase_sector(uint32_t addr);   /* 4KB,  typ 55ms,  max 250ms */
bool extflash_erase_block32(uint32_t addr);  /* 32KB, typ 120ms, max 450ms */
bool extflash_erase_block64(uint32_t addr);  /* 64KB, typ 200ms, max 700ms */

#endif
