/*
 * slots.h - items (still images and videos) in the 128 slots of the external flash
 * (layout: src/usb/proto.h)
 *
 * An item is identified by its first slot and occupies a run of consecutive slots (its
 * span); the other slots of the run are "covered" by it. Stills and videos share one layout:
 * header page at the first slot's base, data right after it.
 */
#ifndef SLOTS_H
#define SLOTS_H

#include <stdint.h>
#include <stdbool.h>
#include "usb/proto.h"

static inline uint32_t slot_base(unsigned slot) { return slot * SLD_SLOT_SIZE; }

/* Re-reads all headers into the cache (and publishes them to USB). */
void slots_scan(void);

const sld_header_t *slots_header(unsigned first); /* NULL unless an item starts here      */
bool slots_displayable(unsigned first);           /* item starts here and is LCD_W x LCD_H */
int  slots_owner(unsigned slot);                  /* first slot of the item covering
                                                     `slot`, -1 when free                 */
uint32_t slots_data_addr(const sld_header_t *h);  /* flash address of the item's data     */

/* Prepares a write session: checks the item limit and deletes every item overlapping the
 * new one (header sectors first). The new item's slots are erased while it is programmed,
 * see slots_erase_ahead(). */
bool slots_prepare(const sld_write_begin_t *begin);

/* Erase blocks from *erased_to (32KB aligned, inside the item) until it reaches `need`
 * (exclusive end address of the next program). `limit` = end of the item's last slot.
 * Uses 64KB erases where a whole aligned 64KB block lies inside the item. */
bool slots_erase_ahead(uint32_t *erased_to, uint32_t need, uint32_t limit);

bool slots_delete(unsigned slot);  /* item covering `slot`: its header sector (4KB) */

/* Read back `length` bytes of data and compare the CRC with begin->crc32;
 * on success write the header (commit). buf is a scratch buffer (multiple of 4 bytes). */
bool slots_commit(const sld_write_begin_t *begin, uint8_t *buf, uint32_t buf_size,
                  uint32_t *crc_out);

#endif
