/*
 * proto.h - Slideshow USB protocol and external-flash slot format.
 * Shared by the USB side (src/usb), the main side (src/) and documented for host/slides.py
 * and web/slides-core.js.
 * SDK-independent: only <stdint.h>.
 *
 * Transport: vendor-class interface + WinUSB (MS OS 2.0), EP0 vendor requests + Bulk OUT EP1.
 *
 * Write sequence (host):
 *   1. WRITE_BEGIN (OUT, sld_write_begin_t)   -> device state ERASING (deletes the items the
 *      new one overlaps; its slots are erased block by block while the data is received)
 *   2. poll GET_STATUS until state == RECEIVING
 *   3. send exactly `length` bytes on Bulk OUT EP 0x01 (device NAKs while programming or
 *      erasing). Every transfer except the last must be a multiple of 64 bytes (packets are
 *      stored into 256-byte flash pages; a short packet mid-page would be rejected as overrun).
 *   4. poll GET_STATUS until DONE (CRC verified, header written) or ERROR
 *
 * Live display (info.features & SLD_FEAT_LIVE): pictures go straight to the LCD, not to the
 * flash. Per frame: LIVE_FRAME (OUT, sld_live_frame_t), then exactly `length` bytes on Bulk
 * OUT (same 64-byte rule), then the next LIVE_FRAME; no polling needed. LIVE_FRAME STALLs
 * (host retries) while the previous frame's data is incomplete or its header has not been
 * taken by the main loop yet, during a write / verify, or when the frame is invalid.
 * Live mode ends with LIVE_END (accepted at any time, also mid-frame: a restarted host sends
 * it first), a slideshow command (SHOW, WRITE_BEGIN, DELETE, SET_INTERVAL, VERIFY, ABORT),
 * USB bus reset / suspend (unplugged), or the frame's timeout_ms. While live, the switches
 * do nothing on the device; GET_INPUT reports them.
 */
#ifndef SLD_PROTO_H
#define SLD_PROTO_H

#include <stdint.h>

#define SLD_PROTO_VERSION 5   /* 1: 4 x 128KB raw slots, 2: 16 x 32KB slots + BC1,
                                 3: 128 x 32KB slots, stills in 0..15, BC1 videos anywhere,
                                 4: one layout for stills and videos, any slot, any LCD size,
                                 5: loop count per video (WRITE_BEGIN 56 bytes, header v2);
                                    formats 4..7 (BC1 8x4 / 8x8) were added later within 5:
                                    hosts check sld_info_t.formats */

/* ---- External flash layout (AT25SF321B, 4MB) ----
 * 128 slots x 32KB. Slot n at n * 32KB. An "item" is a still image or a video; it starts at
 * any slot base and occupies consecutive slots:
 *          +0x000 header (sld_header_t, written last = commit marker)
 *          +0x100 data: one picture (still) or `frames` pictures back to back (video)
 *          span = ceil((0x100 + length) / 32KB) slots
 * A picture is LCD_W x LCD_H (sld_info_t lcd_w/lcd_h): w*h*2 bytes of RGB565 BE, w*h/2 bytes of
 * BC1 (4x4 blocks), w*h*3/8 of BC1 8x4 or w*h*5/16 of BC1 8x8 (see bc1.h), e.g.
 *   240x240: RGB565 115,200B (4 slots), BC1 28,800B, 8x4 21,600B, 8x8 18,000B (1 slot each);
 *   320x240: RGB565 153,600B (5 slots), BC1 38,400B (2 slots), 8x4 28,800B, 8x8 24,000B (1).
 * At most SLD_MAX_ITEMS items (their headers are cached in RAM).
 *
 * Scan: every slot base is checked for a header; a valid one claims its span, the scan
 * continues after it. Writing an item deletes the items it overlaps (their header sectors
 * are erased first). Delete = erase the 4KB sector holding the header.
 * Protocol 3 headers (magic "SLD1"/"SLV1") are not recognized: such contents read as free. */
#define SLD_TOTAL_SLOTS   128u        /* all slots (4MB / 32KB)                    */
#define SLD_MAX_ITEMS     20u         /* stills + videos                           */
#define SLD_SLOT_SIZE     0x8000u
#define SLD_DATA_OFFSET   0x100u      /* data starts after the header page         */
#define SLD_NO_SLOT       0xFFu

#define SLD_ITEM_MAGIC    0x34494C53u /* "SLI4": item header (protocols 4 and 5) */
#define SLD_ITEM_VERSION  2u          /* 2: loops; 1 (protocol 4) is still read, loops = 1 */
#define SLD_LOOPS_FOREVER 0u          /* video loops: play it until switched with SW2 / SW3 */
#define SLD_INFO_MAGIC    0x53444C53u /* "SLDS" */

#define SLD_FMT_RGB565_BE    0u       /* still, raw RGB565, big-endian, row-major       */
#define SLD_FMT_BC1          1u       /* still, BC1/DXT1 blocks, row-major, see bc1.h  */
#define SLD_FMT_VIDEO_BC1    2u       /* video, BC1 frames back to back                 */
#define SLD_FMT_VIDEO_RGB565 3u       /* video, raw RGB565 BE frames (for measuring)    */
#define SLD_FMT_BC1_8X4      4u       /* still, BC1 with 8x4-pixel blocks (12 bytes)    */
#define SLD_FMT_VIDEO_BC1_8X4 5u      /* video, BC1 8x4 frames back to back             */
#define SLD_FMT_BC1_8X8      6u       /* still, BC1 with 8x8-pixel blocks (20 bytes)    */
#define SLD_FMT_VIDEO_BC1_8X8 7u      /* video, BC1 8x8 frames back to back             */
/* sld_info_t.formats has 8 bits: format 7 is the last one it can announce */
#define SLD_FORMATS       ((1u << SLD_FMT_RGB565_BE) | (1u << SLD_FMT_BC1) | \
                           (1u << SLD_FMT_VIDEO_BC1) | (1u << SLD_FMT_VIDEO_RGB565) | \
                           (1u << SLD_FMT_BC1_8X4) | (1u << SLD_FMT_VIDEO_BC1_8X4) | \
                           (1u << SLD_FMT_BC1_8X8) | (1u << SLD_FMT_VIDEO_BC1_8X8))

#define SLD_MIN_FRAME_US  20000u      /* fastest accepted frame period (50fps)        */
#define SLD_MAX_FRAME_US  1000000u    /* slowest accepted frame period (1fps)         */

typedef struct __attribute__((packed)) {
    uint32_t magic;       /* SLD_ITEM_MAGIC                        */
    uint8_t  version;     /* SLD_ITEM_VERSION (1 or 2)             */
    uint8_t  loops;       /* video: times played before the next item, 0 = forever (see
                             sld_loops; version 1: 0, played once). still: 0 */
    uint16_t format;      /* SLD_FMT_xxx                           */
    uint16_t width;
    uint16_t height;
    uint32_t length;      /* data bytes (video: all frames)        */
    uint32_t crc32;       /* zlib CRC-32 of the data bytes         */
    char     name[32];    /* NUL padded                            */
    uint8_t  slot;        /* first slot of the item                */
    uint8_t  span;        /* number of slots                       */
    uint16_t frames;      /* video: frame count (still: 0)         */
    uint32_t frame_us;    /* video: frame period in us (still: 0)  */
    uint32_t hdr_crc;     /* zlib CRC-32 of the preceding 60 bytes */
} sld_header_t;
_Static_assert(sizeof(sld_header_t) == 64, "sld_header_t size");

static inline int sld_is_video(uint16_t format)
{
    return format == SLD_FMT_VIDEO_BC1 || format == SLD_FMT_VIDEO_RGB565 ||
           format == SLD_FMT_VIDEO_BC1_8X4 || format == SLD_FMT_VIDEO_BC1_8X8;
}

/* Times a video plays before the slideshow moves on; SLD_LOOPS_FOREVER = never */
static inline unsigned sld_loops(const sld_header_t *h)
{
    return h->version >= 2u ? h->loops : 1u;
}

/* Uncompressed pixels (drawn as-is) */
static inline int sld_is_raw(uint16_t format)
{
    return format == SLD_FMT_RGB565_BE || format == SLD_FMT_VIDEO_RGB565;
}

/* BC1 family: block width in pixels (0 = not BC1) */
static inline unsigned sld_block_w(uint16_t format)
{
    switch (format) {
    case SLD_FMT_BC1:
    case SLD_FMT_VIDEO_BC1:
        return 4u;
    case SLD_FMT_BC1_8X4:
    case SLD_FMT_VIDEO_BC1_8X4:
    case SLD_FMT_BC1_8X8:
    case SLD_FMT_VIDEO_BC1_8X8:
        return 8u;
    default:
        return 0;
    }
}

/* BC1 family: block height in pixels (0 = not BC1) */
static inline unsigned sld_block_h(uint16_t format)
{
    if (format == SLD_FMT_BC1_8X8 || format == SLD_FMT_VIDEO_BC1_8X8)
        return 8u;
    return sld_block_w(format) ? 4u : 0;
}

/* BC1 family: bytes of one block (two colors + 2 bits per pixel): 8, 12 or 20 */
static inline unsigned sld_block_bytes(uint16_t format)
{
    return 4u + sld_block_w(format) * sld_block_h(format) / 4u;
}

/* Bytes of one picture (a still image or one video frame); 0 = unsupported size */
static inline uint32_t sld_image_length(uint16_t format, uint16_t w, uint16_t h)
{
    if (w == 0 || h == 0)
        return 0;
    if (sld_is_raw(format))
        return (uint32_t)w * h * 2u;
    unsigned bw = sld_block_w(format), bh = sld_block_h(format);
    if (bw == 0 || w % bw != 0 || h % bh != 0)
        return 0;
    return (uint32_t)(w / bw) * (h / bh) * sld_block_bytes(format);
}

/* Slots an item with `length` data bytes occupies */
static inline unsigned sld_span(uint32_t length)
{
    return (unsigned)((SLD_DATA_OFFSET + length + SLD_SLOT_SIZE - 1u) / SLD_SLOT_SIZE);
}

/* ---- Vendor requests (bmRequestType 0xC0 = IN, 0x40 = OUT) ---- */
#define SLD_VREQ_GET_INFO     0x01 /* IN : sld_info_t                                    */
#define SLD_VREQ_GET_STATUS   0x02 /* IN : sld_status_t                                  */
#define SLD_VREQ_GET_SLOT     0x03 /* IN : sld_header_t of the item covering slot wIndex
                                      (its .slot is the first slot; all 0 = empty)       */
#define SLD_VREQ_GET_MAP      0x04 /* IN : SLD_TOTAL_SLOTS bytes, first slot of the item
                                      covering each slot (SLD_NO_SLOT = free)            */
#define SLD_VREQ_GET_VERIFY   0x05 /* IN : sld_verify_t, result of the last VERIFY       */
#define SLD_VREQ_WRITE_BEGIN  0x10 /* OUT: sld_write_begin_t                             */
#define SLD_VREQ_ABORT        0x11 /* no data: abort a write session                     */
#define SLD_VREQ_DELETE       0x12 /* no data: delete the item covering slot wIndex      */
#define SLD_VREQ_SHOW         0x13 /* no data: show the item covering slot wIndex now    */
#define SLD_VREQ_SET_INTERVAL 0x14 /* no data: interval ms = wValue | wIndex << 16, 0 = pause */
#define SLD_VREQ_VERIFY       0x15 /* no data: re-read every stored item and check its CRC,
                                      wValue rounds (0 = 1). State VERIFYING (programmed =
                                      bytes read of expected), then DONE, or ERROR with
                                      SLD_ERR_CRC; details in GET_VERIFY                  */
#define SLD_VREQ_BOOTLOADER   0x16 /* no data: restart into the CAT Bootloader (USB detaches,
                                      the bootloader enumerates as F055:6585, see
                                      boot/catboot_proto.h). STALL while a write/verify runs */
#define SLD_VREQ_LIVE_FRAME   0x17 /* OUT: sld_live_frame_t, then `length` bytes on Bulk OUT */
#define SLD_VREQ_LIVE_END     0x18 /* no data: leave live mode, the slideshow resumes      */
#define SLD_VREQ_GET_INPUT    0x19 /* IN : sld_input_t (switches, live mode)               */
/* 0x20 is the MS OS 2.0 vendor code (see usb_config.h) */

typedef struct __attribute__((packed)) {
    uint32_t magic;        /* SLD_INFO_MAGIC                           */
    uint8_t  proto;        /* SLD_PROTO_VERSION                        */
    uint8_t  max_items;    /* SLD_MAX_ITEMS                            */
    uint8_t  flash_ok;     /* 1 = expected flash detected and writable */
    uint8_t  formats;      /* bit n = SLD_FMT n supported              */
    uint32_t jedec;        /* e.g. 0x001F8701 (AT25SF321B)             */
    uint32_t slot_size;
    uint8_t  total_slots;  /* SLD_TOTAL_SLOTS                          */
    uint8_t  features;     /* SLD_FEAT_xxx (0 in older firmware)       */
    uint16_t map_gen;      /* changes whenever an item is added/removed */
    uint16_t lcd_w;        /* picture size = LCD size (landscape)      */
    uint16_t lcd_h;
    uint32_t interval_ms;  /* 0 = slideshow paused                     */
    uint32_t uptime_ms;
    uint32_t flash_size;
    uint32_t reserved;
} sld_info_t;
_Static_assert(sizeof(sld_info_t) == 40, "sld_info_t size");

#define SLD_FEAT_LIVE     0x01u /* LIVE_FRAME / LIVE_END */
#define SLD_FEAT_INPUT    0x02u /* GET_INPUT             */
#define SLD_FEATURES      (SLD_FEAT_LIVE | SLD_FEAT_INPUT)

#define SLD_SHOWN_LIVE    0xFEu /* sld_status_t.shown_slot while live frames are shown */

enum {
    SLD_ST_IDLE      = 0,
    SLD_ST_ERASING   = 1,
    SLD_ST_RECEIVING = 2,
    SLD_ST_VERIFYING = 3,
    SLD_ST_DONE      = 4,
    SLD_ST_ERROR     = 5,
};

enum {
    SLD_ERR_NONE      = 0,
    SLD_ERR_NO_FLASH  = 1,
    SLD_ERR_BAD_PARAM = 2,
    SLD_ERR_ERASE     = 3,
    SLD_ERR_PROGRAM   = 4,
    SLD_ERR_OVERRUN   = 5, /* more bulk data than announced */
    SLD_ERR_CRC       = 6, /* read-back CRC mismatch        */
    SLD_ERR_ABORTED   = 7,
    SLD_ERR_USB_RESET = 8,
};

typedef struct __attribute__((packed)) {
    uint8_t  state;        /* SLD_ST_xxx                         */
    uint8_t  error;        /* SLD_ERR_xxx                        */
    uint8_t  slot;         /* slot of the current/last session   */
    uint8_t  shown_slot;   /* first slot on screen, 0xFF = none,
                              SLD_SHOWN_LIVE = live display      */
    uint32_t expected;     /* bytes announced by WRITE_BEGIN     */
    uint32_t received;     /* bytes received on Bulk OUT         */
    uint32_t programmed;   /* bytes programmed into flash        */
    uint32_t draw_us;      /* last picture / frame: drawing time */
    uint32_t draw_max_us;  /* slowest frame since the item was shown */
    uint16_t frame;        /* video: frame on screen             */
    uint16_t late;         /* video: frames drawn after their time since shown */
    uint32_t drawn;        /* pictures drawn since power-up (frame rate = its rate of
                              change)                               */
} sld_status_t;
_Static_assert(sizeof(sld_status_t) == 32, "sld_status_t size");

/* Result of VERIFY (flash read test) */
typedef struct __attribute__((packed)) {
    uint8_t  items;        /* items checked per round                  */
    uint8_t  bad;          /* failed checks, all rounds (saturates)    */
    uint8_t  first_bad;    /* first slot of the first failure, 0xFF    */
    uint8_t  rounds;
    uint32_t bytes;        /* bytes read, all rounds                   */
    uint32_t ms;           /* time taken                               */
    uint32_t reserved;
} sld_verify_t;
_Static_assert(sizeof(sld_verify_t) == 16, "sld_verify_t size");

/* slot: first slot (0..127), the item must end by slot 127.
 * width/height must be the LCD size (checked by the USB side against sld_info_t).
 * length = sld_image_length() for a still, frames * sld_image_length() for a video.
 * Items that overlap the new one are deleted; the others must leave room under
 * SLD_MAX_ITEMS. */
typedef struct __attribute__((packed)) {
    uint8_t  slot;
    uint8_t  format;       /* SLD_FMT_xxx                        */
    uint16_t width;
    uint16_t height;
    uint16_t frames;       /* video: frame count (still: 0)      */
    uint32_t length;
    uint32_t crc32;        /* zlib CRC-32 of the data bytes      */
    char     name[32];
    uint32_t frame_us;     /* video: frame period in us (still: 0) */
    uint8_t  loops;        /* video: times played, 0 = forever (still: ignored) */
    uint8_t  reserved[3];
} sld_write_begin_t;
_Static_assert(sizeof(sld_write_begin_t) == 56, "sld_write_begin_t size");

/* Format/size/slot rules of an item, shared by WRITE_BEGIN (USB side, slots.c) and the
 * header check of the scan. The item count limit and the LCD size are checked separately. */
static inline int sld_item_ok(uint16_t format, uint16_t w, uint16_t h, uint16_t frames,
                              uint32_t length, uint32_t frame_us, unsigned slot)
{
    if (format >= 8 || !(SLD_FORMATS & (1u << format)))
        return 0;
    uint32_t pic = sld_image_length(format, w, h);
    if (pic == 0 || pic > SLD_TOTAL_SLOTS * SLD_SLOT_SIZE)
        return 0;
    if (sld_is_video(format)) {
        if (frames == 0 || frames > (SLD_TOTAL_SLOTS * SLD_SLOT_SIZE) / pic) /* no 32-bit overflow below */
            return 0;
        if (length != (uint32_t)frames * pic || frame_us < SLD_MIN_FRAME_US ||
            frame_us > SLD_MAX_FRAME_US)
            return 0;
    } else if (length != pic || frames != 0 || frame_us != 0) {
        return 0;
    }
    return slot < SLD_TOTAL_SLOTS && slot + sld_span(length) <= SLD_TOTAL_SLOTS;
}

static inline int sld_begin_ok(const sld_write_begin_t *b)
{
    return sld_item_ok(b->format, b->width, b->height, b->frames, b->length, b->frame_us,
                       b->slot);
}

/* One live frame: a window of the LCD, filled row by row from the Bulk OUT data.
 * The rest of the screen keeps what was there (send a full-screen frame first). */
typedef struct __attribute__((packed)) {
    uint8_t  format;       /* a still format: SLD_FMT_RGB565_BE, SLD_FMT_BC1,
                              SLD_FMT_BC1_8X4 or SLD_FMT_BC1_8X8 */
    uint8_t  flags;        /* 0                                  */
    uint16_t x;            /* window, inside lcd_w x lcd_h;      */
    uint16_t y;            /* BC1: w and h multiples of the block size */
    uint16_t w;
    uint16_t h;
    uint16_t reserved;
    uint32_t length;       /* sld_image_length(format, w, h)     */
    uint32_t timeout_ms;   /* leave live mode when no frame follows within this time after
                              this one (0 = stay until LIVE_END / unplugged) */
} sld_live_frame_t;
_Static_assert(sizeof(sld_live_frame_t) == 20, "sld_live_frame_t size");

static inline int sld_live_ok(const sld_live_frame_t *f, uint16_t lcd_w, uint16_t lcd_h)
{
    if (f->format != SLD_FMT_RGB565_BE && f->format != SLD_FMT_BC1 &&
        f->format != SLD_FMT_BC1_8X4 && f->format != SLD_FMT_BC1_8X8)
        return 0;
    if (f->w == 0 || f->h == 0 || (uint32_t)f->x + f->w > lcd_w || (uint32_t)f->y + f->h > lcd_h)
        return 0;
    uint32_t n = sld_image_length(f->format, f->w, f->h);
    return n != 0 && f->length == n;
}

/* Switches (GET_INPUT). Bit n of held = SW(n+1). */
typedef struct __attribute__((packed)) {
    uint8_t  held;         /* debounced state                                  */
    uint8_t  live;         /* 1 = live mode (the switches act only through here) */
    uint8_t  presses[3];   /* presses of SW1..SW3 since power-up, wraps at 256  */
    uint8_t  live_errors;  /* live frames abandoned (data stopped mid-frame or
                              overran), saturates at 255                       */
    uint16_t reserved;
    uint32_t uptime_ms;
} sld_input_t;
_Static_assert(sizeof(sld_input_t) == 12, "sld_input_t size");

#endif /* SLD_PROTO_H */
