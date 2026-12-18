/*
 * usbapp.h - bridge between the USB interrupt (vendor requests, Bulk OUT) and the main loop.
 * SDK-independent: safe to include from SDK translation units.
 *
 * Rules:
 *  - The USB ISR never touches SPI/flash/LCD. It only records commands and buffers data.
 *  - The main loop takes commands (usbapp_take_cmd), programs queued pages
 *    (usbapp_peek_page / usbapp_release_page) and publishes state (usbapp_set_*).
 *  - Live frames use the same page queue: the main loop takes a frame header
 *    (usbapp_live_take) and then exactly its `length` bytes of pages, which it sends to the
 *    LCD. A frame never shares a page with the next one.
 */
#ifndef USBAPP_H
#define USBAPP_H

#include <stdint.h>
#include <stdbool.h>
#include "proto.h"

#define USBAPP_PAGE_SIZE 256u /* = flash page size */

enum {
    USBAPP_CMD_NONE = 0,
    USBAPP_CMD_BEGIN,     /* arg: begin                          */
    USBAPP_CMD_ABORT,
    USBAPP_CMD_DELETE,    /* arg: slot                           */
    USBAPP_CMD_SHOW,      /* arg: slot                           */
    USBAPP_CMD_INTERVAL,  /* arg: value (ms)                     */
    USBAPP_CMD_VERIFY,    /* arg: value (rounds)                 */
    USBAPP_CMD_BOOTLOADER,/* restart into the CAT Bootloader     */
    USBAPP_CMD_LIVE_END,  /* leave live mode (LIVE_END, USB bus reset); the live
                             reception is already stopped           */
};

typedef struct {
    uint8_t           cmd;
    uint8_t           slot;
    uint32_t          value;
    sld_write_begin_t begin;
} usbapp_cmd_t;

void usbapp_init(void);  /* USB clock must already be 48MHz; enables the USB interrupt */

/* Main loop side */
bool usbapp_take_cmd(usbapp_cmd_t *out);
bool usbapp_has_cmd(void); /* a command is waiting (the main loop must not sleep) */
bool usbapp_bus_suspended(void); /* no USB host activity (standalone, or host suspended) */
void usbapp_detach(void); /* D+ pull-up off: the host sees the device unplugged (before a reset) */

/* lcd_w/lcd_h: picture size = LCD size; WRITE_BEGIN accepts only this size */
void usbapp_set_info(bool flash_ok, uint32_t jedec, uint16_t lcd_w, uint16_t lcd_h);
void usbapp_set_interval(uint32_t ms);
/* Stored items: owner[SLD_TOTAL_SLOTS] = first slot covering each slot (SLD_NO_SLOT = free),
 * items[SLD_MAX_ITEMS] = their headers (magic 0 = none). Copied. */
void usbapp_set_map(const uint8_t *owner, const sld_header_t *items);
void usbapp_set_shown(uint8_t slot);
/* Drawing statistics of the item on screen (see sld_status_t). draw_us != 0 also counts
 * one more picture drawn (sld_status_t.drawn); all 0 resets the statistics only. */
void usbapp_set_draw(uint32_t draw_us, uint32_t draw_max_us, uint16_t frame, uint16_t late);
void usbapp_set_state(uint8_t state, uint8_t error);
/* Progress of a non-write operation (VERIFY): GET_STATUS expected / programmed */
void usbapp_set_progress(uint32_t expected, uint32_t done);
void usbapp_set_verify(const sld_verify_t *result);
uint8_t usbapp_state(void);

/* Write session: call after the slot is erased; arms Bulk OUT. */
void usbapp_rx_start(uint8_t slot, uint32_t expected);
/* Stop receiving (abort/error). Pending data is discarded so the host write completes. */
void usbapp_rx_stop(void);
/* Next full (or final partial) page in arrival order, or NULL. */
const uint8_t *usbapp_peek_page(uint16_t *len);
/* The page from usbapp_peek_page has been programmed: free it, resume reception. */
void usbapp_release_page(uint16_t len);

/* Live display: the next frame header accepted by LIVE_FRAME, if any. Its data follows in
 * the pages (usbapp_peek_page / usbapp_release_page). */
bool usbapp_live_take(sld_live_frame_t *out);
/* Stop live reception: drop the pending header and the queued pages; later Bulk OUT data
 * is discarded until the next LIVE_FRAME. */
void usbapp_live_stop(void);
void usbapp_live_frame_error(void); /* a frame was abandoned (sld_input_t.live_errors) */
void usbapp_set_live(bool on);      /* sld_input_t.live */
/* Switches: held = debounced state, pressed = switches that went down now (counted) */
void usbapp_set_buttons(uint8_t held, uint8_t pressed);

#endif
