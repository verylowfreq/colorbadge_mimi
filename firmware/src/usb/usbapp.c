/*
 * usbapp.c - slideshow vendor protocol on top of usbd.c (replaces the tutorial's vendor.c).
 *
 * Runs in the USB interrupt except for the usbapp_* functions called by the main loop,
 * which protect shared state with irq_save()/irq_restore().
 *
 * Bulk OUT data path (flow control by NAK, as in the tutorial's loopback FIFO):
 *   packet -> page buffer [fill] ; when 256 bytes (or the last byte) arrived the page is queued
 *   and filling switches to the other buffer. If that one is still queued, STAT_RX stays NAK
 *   (out_paused) until the main loop has programmed and released a page.
 * The same path carries live frames (LIVE_FRAME): a frame's last page is queued short, so
 * the next frame starts on a fresh page; OUT stays NAKed between frames until the next
 * LIVE_FRAME arms it.
 */
#include <stdint.h>
#include <stdbool.h>
#include "ch32v203_regs.h"
#include "usb_std.h"
#include "usb_config.h"
#include "system.h"
#include "dbglog.h"
#include "desc.h"
#include "usbd.h"
#include "usbapp.h"

/* ---- Shared with the main loop ---- */
static sld_info_t   info;
static sld_status_t status;
static sld_header_t item_hdr[SLD_MAX_ITEMS];    /* magic 0 = none */
static uint8_t      slot_map[SLD_TOTAL_SLOTS] = { [0 ... SLD_TOTAL_SLOTS - 1] = SLD_NO_SLOT };
static const sld_header_t empty_hdr;
static sld_verify_t verify_res = { .first_bad = SLD_NO_SLOT };
static usbapp_cmd_t mailbox;           /* mailbox.cmd != NONE: pending */
static volatile bool abort_pending;
static sld_input_t  input;

/* ---- Live frames ---- */
static sld_live_frame_t live_buf;      /* LIVE_FRAME data stage            */
static sld_live_frame_t live_next;     /* accepted, not yet taken by main  */
static volatile bool    live_next_valid;
static bool             live_rx;       /* Bulk OUT carries live frame data */
static uint32_t         live_rx_expected;
static uint32_t         live_rx_received;
static volatile bool    live_end_pending; /* LIVE_END / bus reset: main leaves live mode */

/* ---- Bulk OUT page buffers ---- */
static uint8_t           page_buf[2][USBAPP_PAGE_SIZE] __attribute__((aligned(4))); /* LCD DMA */
static volatile uint16_t page_len[2];  /* != 0: queued for the main loop */
static uint8_t           fill_idx;     /* buffer the ISR fills    */
static uint16_t          fill_off;
static uint8_t           prog_idx;     /* buffer the main loop takes next */
static volatile bool     out_paused;

/* Snapshot for multi-packet control IN replies (main may update the source meanwhile) */
static uint8_t reply_buf[SLD_TOTAL_SLOTS];
static sld_write_begin_t begin_buf;

static bool busy_state(uint8_t st)
{
    return st == SLD_ST_ERASING || st == SLD_ST_RECEIVING || st == SLD_ST_VERIFYING;
}

static void reply_copy(const void *src, uint16_t len)
{
    const uint8_t *s = src;
    for (uint16_t i = 0; i < len; i++)
        reply_buf[i] = s[i];
    usbd_ep0_reply(reply_buf, len);
}

/* A live frame is being received, or its header waits for the main loop */
static bool live_busy(void)
{
    return live_rx || live_next_valid;
}

static void live_error_count(void)
{
    if (input.live_errors < 255u)
        input.live_errors++;
}

static bool post_cmd(uint8_t cmd, uint8_t slot, uint32_t value)
{
    if (mailbox.cmd != USBAPP_CMD_NONE || busy_state(status.state) || live_busy())
        return false; /* -> STALL: host retries later */
    mailbox.slot  = slot;
    mailbox.value = value;
    mailbox.cmd   = cmd;
    return true;
}

/* Header of the item covering `slot` (all zero when free) */
static const sld_header_t *item_header(unsigned slot)
{
    uint8_t o = slot_map[slot];
    if (o == SLD_NO_SLOT)
        return &empty_hdr;
    for (unsigned i = 0; i < SLD_MAX_ITEMS; i++) {
        if (item_hdr[i].magic == SLD_ITEM_MAGIC && item_hdr[i].slot == o)
            return &item_hdr[i];
    }
    return &empty_hdr;
}

/* A new item at [first, first + span) must leave room under SLD_MAX_ITEMS */
static bool item_room(unsigned first, unsigned span)
{
    unsigned keep = 0;
    for (unsigned i = 0; i < SLD_MAX_ITEMS; i++) {
        const sld_header_t *h = &item_hdr[i];
        if (h->magic == SLD_ITEM_MAGIC && (h->slot + h->span <= first || h->slot >= first + span))
            keep++;
    }
    return keep < SLD_MAX_ITEMS;
}

static void pages_reset(void)
{
    page_len[0] = page_len[1] = 0;
    fill_idx = prog_idx = 0;
    fill_off   = 0;
    out_paused = false;
}

/* ------------------------------------------------------------------ */
/* usbd.c callbacks (USB interrupt context)                            */
/* ------------------------------------------------------------------ */
void vendor_configured(uint8_t config)
{
    if (busy_state(status.state))
        abort_pending = true; /* bus reset / deconfigure during a session */
    if (live_busy() || input.live) {
        live_rx          = false;
        live_next_valid  = false;
        live_end_pending = true; /* the host is gone (or starts over): back to the slideshow */
    }
    pages_reset();
    if (config && status.state == SLD_ST_RECEIVING)
        usbd_ep_rx_enable(EP_BULK_OUT);
}

void vendor_ep_out(uint8_t ep_addr)
{
    if (ep_addr != EP_BULK_OUT)
        return;

    uint32_t received, expected;
    bool     live = false;
    if (status.state == SLD_ST_RECEIVING) {
        received = status.received;
        expected = status.expected;
    } else if (live_rx) {
        received = live_rx_received;
        expected = live_rx_expected;
        live     = true;
    } else {
        /* Not expecting data (aborted / stray): swallow it so the host does not hang. */
        usbd_ep_rx_enable(EP_BULK_OUT);
        return;
    }

    uint16_t n = usbd_ep_rx_count(EP_BULK_OUT);
    if (received + n > expected || fill_off + n > USBAPP_PAGE_SIZE) {
        if (live) {
            /* Malformed frame: discard the rest of the transfer. The main loop abandons the
             * frame after LIVE_STALL_MS and counts the error there (once). */
            live_rx = false;
        } else {
            status.state  = SLD_ST_ERROR;
            status.error  = SLD_ERR_OVERRUN;
            abort_pending = true;
        }
        usbd_ep_rx_enable(EP_BULK_OUT);
        return;
    }
    usbd_ep_read(EP_BULK_OUT, &page_buf[fill_idx][fill_off], n);
    fill_off += n;
    received += n;
    if (live)
        live_rx_received = received;
    else
        status.received = received;

    if (fill_off == USBAPP_PAGE_SIZE || received == expected) {
        page_len[fill_idx] = fill_off;   /* queue it */
        fill_idx ^= 1u;
        fill_off = 0;
        if (received == expected) {
            if (live)
                live_rx = false;         /* frame complete; the next LIVE_FRAME re-arms */
            return;                      /* all data in; leave OUT NAKed */
        }
        if (page_len[fill_idx] != 0) {
            out_paused = true;           /* other page still being programmed */
            return;
        }
    }
    usbd_ep_rx_enable(EP_BULK_OUT);
}

void vendor_ep_in_done(uint8_t ep_addr)
{
    (void)ep_addr; /* no IN endpoints */
}

static bool begin_done(const usb_setup_t *req, uint16_t received)
{
    (void)req;
    if (received != sizeof(begin_buf) || !info.flash_ok)
        return false;
    if (!sld_begin_ok(&begin_buf))
        return false;
    if (begin_buf.width != info.lcd_w || begin_buf.height != info.lcd_h)
        return false; /* only pictures of the LCD size are displayed */
    if (!item_room(begin_buf.slot, sld_span(begin_buf.length)))
        return false;
    if (mailbox.cmd != USBAPP_CMD_NONE || busy_state(status.state))
        return false;

    if (live_busy() || live_end_pending)
        return false;

    mailbox.begin = begin_buf;
    mailbox.slot  = begin_buf.slot;
    mailbox.cmd   = USBAPP_CMD_BEGIN;

    status.state      = SLD_ST_ERASING;
    status.error      = SLD_ERR_NONE;
    status.slot       = begin_buf.slot;
    status.expected   = begin_buf.length;
    status.received   = 0;
    status.programmed = 0;
    return true;
}

static bool live_done(const usb_setup_t *req, uint16_t received)
{
    (void)req;
    if (received != sizeof(live_buf) || !sld_live_ok(&live_buf, info.lcd_w, info.lcd_h))
        return false;
    if (busy_state(status.state) || mailbox.cmd != USBAPP_CMD_NONE || abort_pending ||
        live_end_pending || live_busy() || !usbd_configured())
        return false; /* -> STALL: host retries */

    live_next        = live_buf;
    live_next_valid  = true;
    live_rx_expected = live_buf.length;
    live_rx_received = 0;
    live_rx          = true;
    /* The previous frame's last page went out short, so fill_off is 0 here. If the buffer to
     * fill is still queued, the main loop's usbapp_release_page() arms OUT. */
    if (page_len[fill_idx] != 0)
        out_paused = true;
    else
        usbd_ep_rx_enable(EP_BULK_OUT);
    return true;
}

bool vendor_control_request(const usb_setup_t *req)
{
    dbglog(LOG_VENDOR, req->bRequest, req->wLength);

    if (req->bRequest == MS_VENDOR_CODE) {
        if (req->wIndex == MS_OS_20_DESCRIPTOR_INDEX && (req->bmRequestType & USB_REQ_DIR_IN)) {
            usbd_ep0_reply(desc_ms_os_20, desc_ms_os_20_len);
            return true;
        }
        return false;
    }

    bool dir_in = (req->bmRequestType & USB_REQ_DIR_IN) != 0;

    switch (req->bRequest) {
    case SLD_VREQ_GET_INFO:
        if (!dir_in) return false;
        info.uptime_ms = millis();
        reply_copy(&info, sizeof(info));
        return true;

    case SLD_VREQ_GET_STATUS:
        if (!dir_in) return false;
        reply_copy(&status, sizeof(status));
        return true;

    case SLD_VREQ_GET_SLOT:
        if (!dir_in || req->wIndex >= SLD_TOTAL_SLOTS) return false;
        reply_copy(item_header(req->wIndex), sizeof(sld_header_t));
        return true;

    case SLD_VREQ_GET_MAP:
        if (!dir_in) return false;
        reply_copy(slot_map, sizeof(slot_map));
        return true;

    case SLD_VREQ_GET_VERIFY:
        if (!dir_in) return false;
        reply_copy(&verify_res, sizeof(verify_res));
        return true;

    case SLD_VREQ_WRITE_BEGIN:
        if (dir_in || req->wLength != sizeof(begin_buf)) return false;
        usbd_ep0_receive(&begin_buf, sizeof(begin_buf), begin_done);
        return true;

    case SLD_VREQ_ABORT:
        if (dir_in) return false;
        abort_pending = true;
        return true;

    case SLD_VREQ_DELETE:
        if (dir_in || req->wIndex >= SLD_TOTAL_SLOTS || !info.flash_ok) return false;
        return post_cmd(USBAPP_CMD_DELETE, (uint8_t)req->wIndex, 0);

    case SLD_VREQ_SHOW:
        if (dir_in || req->wIndex >= SLD_TOTAL_SLOTS) return false;
        return post_cmd(USBAPP_CMD_SHOW, (uint8_t)req->wIndex, 0);

    case SLD_VREQ_SET_INTERVAL:
        if (dir_in) return false;
        return post_cmd(USBAPP_CMD_INTERVAL, 0, (uint32_t)req->wValue | ((uint32_t)req->wIndex << 16));

    case SLD_VREQ_BOOTLOADER:
        if (dir_in) return false;
        return post_cmd(USBAPP_CMD_BOOTLOADER, 0, 0);

    case SLD_VREQ_LIVE_FRAME:
        if (dir_in || req->wLength != sizeof(live_buf)) return false;
        usbd_ep0_receive(&live_buf, sizeof(live_buf), live_done);
        return true;

    case SLD_VREQ_LIVE_END:
        if (dir_in) return false;
        if (!busy_state(status.state)) { /* no live display during a write / verify */
            live_rx          = false;     /* further Bulk OUT data is discarded */
            live_next_valid  = false;
            live_end_pending = true;
        }
        return true;

    case SLD_VREQ_GET_INPUT:
        if (!dir_in) return false;
        input.uptime_ms = millis();
        reply_copy(&input, sizeof(input));
        return true;

    case SLD_VREQ_VERIFY:
        if (dir_in || !info.flash_ok) return false;
        if (!post_cmd(USBAPP_CMD_VERIFY, 0, req->wValue ? req->wValue : 1u)) return false;
        status.state      = SLD_ST_VERIFYING; /* busy from now on: no write can slip in */
        status.error      = SLD_ERR_NONE;
        status.slot       = SLD_NO_SLOT;
        status.expected   = 0;
        status.received   = 0;
        status.programmed = 0;
        return true;

    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* Main loop API                                                       */
/* ------------------------------------------------------------------ */
void usbapp_init(void)
{
    info.magic      = SLD_INFO_MAGIC;
    info.proto      = SLD_PROTO_VERSION;
    info.max_items   = SLD_MAX_ITEMS;
    info.slot_size   = SLD_SLOT_SIZE;
    info.formats     = SLD_FORMATS;
    info.total_slots = SLD_TOTAL_SLOTS;
    info.features    = SLD_FEATURES;
    info.flash_size  = SLD_TOTAL_SLOTS * SLD_SLOT_SIZE;
    status.shown_slot = 0xFF;
    dbglog_init();
    dbglog(LOG_BOOT, 0, 0);
    usbd_init();
}

bool usbapp_take_cmd(usbapp_cmd_t *out)
{
    bool got = false;
    uint32_t m = irq_save();
    if (abort_pending) {
        abort_pending = false;
        out->cmd = USBAPP_CMD_ABORT;
        got = true;
    } else if (live_end_pending) {
        live_end_pending = false;
        out->cmd = USBAPP_CMD_LIVE_END;
        got = true;
    } else if (mailbox.cmd != USBAPP_CMD_NONE) {
        *out = mailbox;
        mailbox.cmd = USBAPP_CMD_NONE;
        got = true;
    }
    irq_restore(m);
    return got;
}

bool usbapp_has_cmd(void)
{
    return *(volatile uint8_t *)&mailbox.cmd != USBAPP_CMD_NONE || abort_pending ||
           live_end_pending || live_next_valid;
}

bool usbapp_bus_suspended(void)
{
    return usbd_suspended() != 0;
}

void usbapp_detach(void)
{
    uint32_t m = irq_save();
    pfic_disable_irq(IRQN_USB_LP_CAN1_RX0);
    EXTEN_CTR &= ~EXTEN_USBD_PU;
    irq_restore(m);
}

void usbapp_set_info(bool flash_ok, uint32_t jedec, uint16_t lcd_w, uint16_t lcd_h)
{
    uint32_t m = irq_save();
    info.flash_ok = flash_ok ? 1u : 0u;
    info.jedec    = jedec;
    info.lcd_w    = lcd_w;
    info.lcd_h    = lcd_h;
    irq_restore(m);
}

void usbapp_set_interval(uint32_t ms)
{
    uint32_t m = irq_save();
    info.interval_ms = ms;
    irq_restore(m);
}

static void copy_bytes(void *dst, const void *src, unsigned n)
{
    uint8_t       *d = dst;
    const uint8_t *p = src;
    while (n--)
        *d++ = *p++;
}

void usbapp_set_map(const uint8_t *owner, const sld_header_t *items)
{
    uint32_t m = irq_save();
    copy_bytes(slot_map, owner, sizeof(slot_map));
    copy_bytes(item_hdr, items, sizeof(item_hdr));
    info.map_gen++;
    irq_restore(m);
}

void usbapp_set_progress(uint32_t expected, uint32_t done)
{
    uint32_t m = irq_save();
    status.expected   = expected;
    status.programmed = done;
    irq_restore(m);
}

void usbapp_set_verify(const sld_verify_t *result)
{
    uint32_t m = irq_save();
    copy_bytes(&verify_res, result, sizeof(verify_res));
    irq_restore(m);
}

void usbapp_set_draw(uint32_t draw_us, uint32_t draw_max_us, uint16_t frame, uint16_t late)
{
    uint32_t m = irq_save();
    status.draw_us     = draw_us;
    status.draw_max_us = draw_max_us;
    status.frame       = frame;
    status.late        = late;
    if (draw_us)
        status.drawn++; /* a picture was drawn (0 = statistics reset) */
    irq_restore(m);
}

void usbapp_set_shown(uint8_t slot)
{
    uint32_t m = irq_save();
    status.shown_slot = slot;
    irq_restore(m);
}

void usbapp_set_state(uint8_t state, uint8_t error)
{
    uint32_t m = irq_save();
    status.state = state;
    status.error = error;
    irq_restore(m);
}

uint8_t usbapp_state(void)
{
    return status.state;
}

void usbapp_rx_start(uint8_t slot, uint32_t expected)
{
    uint32_t m = irq_save();
    pages_reset();
    status.slot       = slot;
    status.expected   = expected;
    status.received   = 0;
    status.programmed = 0;
    status.state      = SLD_ST_RECEIVING;
    status.error      = SLD_ERR_NONE;
    if (usbd_configured())
        usbd_ep_rx_enable(EP_BULK_OUT);
    irq_restore(m);
}

void usbapp_rx_stop(void)
{
    uint32_t m = irq_save();
    bool was_paused = out_paused;
    pages_reset();
    /* If OUT was held off, re-arm it; vendor_ep_out() swallows data outside RECEIVING. */
    if (was_paused && usbd_configured())
        usbd_ep_rx_enable(EP_BULK_OUT);
    irq_restore(m);
}

const uint8_t *usbapp_peek_page(uint16_t *len)
{
    uint16_t n = page_len[prog_idx];
    if (n == 0)
        return 0;
    *len = n;
    return page_buf[prog_idx];
}

void usbapp_release_page(uint16_t len)
{
    uint32_t m = irq_save();
    page_len[prog_idx] = 0;
    prog_idx ^= 1u;
    if (status.state == SLD_ST_RECEIVING)
        status.programmed += len; /* not for live frames */
    if (out_paused) {
        out_paused = false;
        usbd_ep_rx_enable(EP_BULK_OUT);
    }
    irq_restore(m);
}

/* ------------------------------------------------------------------ */
/* Live display, switches                                              */
/* ------------------------------------------------------------------ */
bool usbapp_live_take(sld_live_frame_t *out)
{
    bool got = false;
    uint32_t m = irq_save();
    if (live_next_valid) {
        *out            = live_next;
        live_next_valid = false;
        got             = true;
    }
    irq_restore(m);
    return got;
}

void usbapp_live_stop(void)
{
    uint32_t m = irq_save();
    live_rx         = false;
    live_next_valid = false;
    irq_restore(m);
    usbapp_rx_stop(); /* drop the queued pages; re-arm OUT if held off (data is discarded) */
}

void usbapp_live_frame_error(void)
{
    uint32_t m = irq_save();
    live_error_count();
    irq_restore(m);
}

void usbapp_set_live(bool on)
{
    uint32_t m = irq_save();
    input.live = on ? 1u : 0u;
    irq_restore(m);
}

void usbapp_set_buttons(uint8_t held, uint8_t pressed)
{
    uint32_t m = irq_save();
    input.held = held;
    for (unsigned i = 0; i < 3u; i++)
        if (pressed & (1u << i))
            input.presses[i]++;
    irq_restore(m);
}
