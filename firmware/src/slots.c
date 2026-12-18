/*
 * slots.c - item headers on the external flash: scan, prepare, delete, commit
 * Layout and scan rules: src/usb/proto.h
 *
 * Every change of the stored items ends with a full rescan (slots_scan), so the cache always
 * mirrors the flash. A rescan reads at most 128 header candidates (64 bytes each): a few
 * milliseconds.
 */
#include <stddef.h>
#include <string.h>
#include "slots.h"
#include "extflash.h"
#include "crc32.h"
#include "config.h"
#include "usb/usbapp.h"

_Static_assert(SLD_TOTAL_SLOTS * SLD_SLOT_SIZE <= EXTFLASH_SIZE, "slots exceed the flash");
_Static_assert(SLD_TOTAL_SLOTS <= SLD_NO_SLOT, "slot numbers must fit in a byte");
_Static_assert(SLD_DATA_OFFSET >= sizeof(sld_header_t) && SLD_DATA_OFFSET % EXTFLASH_PAGE == 0,
               "header page");

static sld_header_t items[SLD_MAX_ITEMS];   /* in slot order; magic 0 = none           */
static uint8_t      owner[SLD_TOTAL_SLOTS]; /* first slot covering it, SLD_NO_SLOT = free */

static bool header_ok(const sld_header_t *h, unsigned first)
{
    if (h->magic != SLD_ITEM_MAGIC || h->version < 1u || h->version > SLD_ITEM_VERSION)
        return false;
    if (!sld_item_ok(h->format, h->width, h->height, h->frames, h->length, h->frame_us, first))
        return false;
    if (h->slot != first || h->span != sld_span(h->length))
        return false;
    return crc32_update(0, h, offsetof(sld_header_t, hdr_crc)) == h->hdr_crc;
}

static bool overlaps(const sld_header_t *h, unsigned first, unsigned span)
{
    return h->slot < first + span && first < (unsigned)h->slot + h->span;
}

/* Walks the slot bases; a valid header claims its span and the walk skips over it. */
void slots_scan(void)
{
    unsigned n = 0;

    memset(items, 0, sizeof(items));
    memset(owner, SLD_NO_SLOT, sizeof(owner));
    for (unsigned s = 0; s < SLD_TOTAL_SLOTS && n < SLD_MAX_ITEMS;) {
        sld_header_t h;
        extflash_read(slot_base(s), &h, sizeof(h));
        if (header_ok(&h, s)) {
            items[n++] = h;
            for (unsigned i = 0; i < h.span; i++)
                owner[s + i] = (uint8_t)s;
            s += h.span;
        } else {
            s++;
        }
    }
    usbapp_set_map(owner, items);
}

const sld_header_t *slots_header(unsigned first)
{
    if (first >= SLD_TOTAL_SLOTS || owner[first] != first)
        return 0;
    for (unsigned i = 0; i < SLD_MAX_ITEMS; i++) {
        if (items[i].magic == SLD_ITEM_MAGIC && items[i].slot == first)
            return &items[i];
    }
    return 0;
}

bool slots_displayable(unsigned first)
{
    const sld_header_t *h = slots_header(first);
    return h && h->width == LCD_W && h->height == LCD_H;
}

int slots_owner(unsigned slot)
{
    return slot < SLD_TOTAL_SLOTS && owner[slot] != SLD_NO_SLOT ? owner[slot] : -1;
}

uint32_t slots_data_addr(const sld_header_t *h)
{
    return slot_base(h->slot) + SLD_DATA_OFFSET;
}

static bool erase_header(const sld_header_t *h)
{
    return extflash_erase_sector(slot_base(h->slot)); /* the header page is the sector's first */
}

bool slots_prepare(const sld_write_begin_t *b)
{
    unsigned first = b->slot;
    unsigned span  = sld_span(b->length);
    unsigned keep  = 0;
    bool     ok    = true;

    if (!sld_begin_ok(b))
        return false;

    /* At most SLD_MAX_ITEMS items: the ones this write does not overlap must leave room */
    for (unsigned i = 0; i < SLD_MAX_ITEMS; i++) {
        if (items[i].magic == SLD_ITEM_MAGIC && !overlaps(&items[i], first, span))
            keep++;
    }
    if (keep >= SLD_MAX_ITEMS)
        return false;

    /* Delete every overlapping item: header sector first, so a power loss never leaves a
     * valid header in front of data that is (partly) erased or overwritten. The new item's
     * slots are erased later, block by block (slots_erase_ahead). */
    for (unsigned i = 0; i < SLD_MAX_ITEMS && ok; i++) {
        if (items[i].magic == SLD_ITEM_MAGIC && overlaps(&items[i], first, span))
            ok = erase_header(&items[i]);
    }
    slots_scan();
    return ok;
}

bool slots_erase_ahead(uint32_t *erased_to, uint32_t need, uint32_t limit)
{
    while (*erased_to < need) {
        uint32_t a = *erased_to;
        bool     ok;
        /* D8h erases the aligned 64KB block containing `a`: only when all of it is ours */
        if (a % EXTFLASH_BLOCK64 == 0 && a + EXTFLASH_BLOCK64 <= limit) {
            ok = extflash_erase_block64(a);
            *erased_to = a + EXTFLASH_BLOCK64;
        } else {
            ok = extflash_erase_block32(a);
            *erased_to = a + EXTFLASH_BLOCK32;
        }
        if (!ok)
            return false;
    }
    return true;
}

bool slots_delete(unsigned slot)
{
    int o = slots_owner(slot);
    if (o < 0)
        return true;
    const sld_header_t *h = slots_header((unsigned)o);
    bool ok = h ? erase_header(h) : true;
    slots_scan();
    return ok;
}

bool slots_commit(const sld_write_begin_t *b, uint8_t *buf, uint32_t buf_size, uint32_t *crc_out)
{
    uint32_t base = slot_base(b->slot) + SLD_DATA_OFFSET;
    uint32_t crc  = 0;

    for (uint32_t off = 0; off < b->length; off += buf_size) {
        uint32_t n = b->length - off;
        if (n > buf_size)
            n = buf_size;
        extflash_read(base + off, buf, n);
        crc = crc32_update(crc, buf, n);
    }
    if (crc_out)
        *crc_out = crc;
    if (crc != b->crc32)
        return false;

    sld_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic    = SLD_ITEM_MAGIC;
    h.version  = SLD_ITEM_VERSION;
    h.format   = b->format;
    h.width    = b->width;
    h.height   = b->height;
    h.length   = b->length;
    h.crc32    = b->crc32;
    memcpy(h.name, b->name, sizeof(h.name));
    h.name[sizeof(h.name) - 1] = 0;
    h.slot     = b->slot;
    h.span     = (uint8_t)sld_span(b->length);
    h.frames   = b->frames;
    h.frame_us = b->frame_us;
    h.loops    = sld_is_video(b->format) ? b->loops : 0u;
    h.hdr_crc  = crc32_update(0, &h, offsetof(sld_header_t, hdr_crc));

    if (!extflash_program_page(slot_base(b->slot), &h, sizeof(h)))
        return false;
    slots_scan();
    return slots_header(b->slot) != 0;
}
