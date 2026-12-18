/*
 * app.c - main-loop application
 *
 *  - Executes commands posted by the USB interrupt (usbapp): write session (erase -> program
 *    pages as they arrive -> CRC verify -> header commit), delete, show, slideshow interval.
 *    A video's slots are erased block by block just ahead of the data being programmed.
 *  - Slideshow: cycles through the displayable items of the external flash (still images
 *    and videos, in slot order), streaming each picture flash -> SRAM -> LCD over SPI1.
 *    A still stays for the slideshow interval, a video plays its loop count at its frame rate
 *    (sld_loops: 1 by default, 0 = forever) and then the next item follows. A single item, or
 *    any item while paused (interval 0, or SW2+SW3), repeats. An item picked with SW2 / SW3
 *    stays SLIDESHOW_MANUAL_MS (a video plays its loop count and repeats until then, finishing
 *    its pass); the items after it get the usual interval again.
 *  - Fallback when no slot holds an item: the built-in image (internal non-zero-wait flash)
 *    is shown (drawn once, no scrolling).
 *  - Every picture is LCD_W x LCD_H (items of another size are skipped).
 *  - Live display: frames sent with LIVE_FRAME go straight from the USB page buffers to the
 *    LCD (RGB565 as-is, BC1 decoded one block row at a time). The slideshow stands still
 *    meanwhile; LIVE_END, a slideshow command, USB unplugged or the frame's timeout bring it
 *    back (the item on screen is drawn again). The switches do nothing then (main.c).
 * The display is paused while a write session is active, and while the settings menu
 * (menu.c, SW1 held) is open; a USB command or a live frame closes the menu first. When the
 * menu closes, the item on screen is drawn again.
 */
#include "app.h"
#include "config.h"
#include "debug.h"
#include "timebase.h"
#include "st7789.h"
#include "extflash.h"
#include "slots.h"
#include "image.h"
#include "bc1.h"
#include "crc32.h"
#include "usb/usbapp.h"
#include "bootreq.h"
#include "power.h"
#include "menu.h"

#define SESSION_TIMEOUT_MS 10000u /* abort a write session without progress     */
#define LIVE_STALL_MS      1000u  /* abandon a live frame whose data stops        */

_Static_assert(SLIDESHOW_CHUNK % 4u == 0, "SLIDESHOW_CHUNK must be a multiple of 4");
static uint32_t chunk_words[SLIDESHOW_CHUNK / 4u];
#define CHUNK ((uint8_t *)chunk_words)

/* BC1 drawing (4x4, 8x4 and 8x8 blocks): 4 pixel rows are decoded into a strip while DMA
 * sends the other strip (an 8x8 block row makes two strips). Compressed block rows are read
 * SLIDESHOW_CHUNK / row bytes at a time. */
#define BC1_ROW_BYTES_MAX (LCD_W / 8u * 20u) /* 8x8: 600 for 240, 800 for 320 (4x4: 480 / 640) */
#define BC1_STRIP_PX      (LCD_W * 4u)
_Static_assert(LCD_W % 4u == 0 && LCD_H % 4u == 0, "BC1 needs multiples of 4");
_Static_assert(SLIDESHOW_CHUNK >= BC1_ROW_BYTES_MAX, "SLIDESHOW_CHUNK too small for BC1");
/* Also lent to the menu (app_scratch) while the slideshow is stopped */
static uint16_t bc1_strip[2][BC1_STRIP_PX] __attribute__((aligned(4)));

#define IMAGE_BYTES (LCD_W * LCD_H * 2u)

static bool     flash_ok;
static uint32_t interval_ms = SLIDESHOW_INTERVAL_MS;

/* ---- display state ---- */
enum { DISP_NONE, DISP_SLIDES, DISP_FALLBACK };
static uint8_t  disp = DISP_NONE;
static int      shown = -1;      /* first slot of the item on screen, -1 = none */
static uint32_t next_change;     /* slideshow: when the item on screen may give way */
static bool     manual;          /* the item on screen was picked with SW2 / SW3 */
static bool     paused;          /* SW2 + SW3: the slideshow stands still */
static uint32_t vid_t0;          /* video: millis() of frame 0 */
static uint32_t vid_frame;       /* video: next frame to draw */
static uint32_t vid_passes;      /* video: times played to the end since shown */
static uint32_t draw_max_us;     /* slowest picture since the item was shown */
static uint16_t vid_late;        /* frames started more than one period late */
static bool     redraw;          /* the menu covered the screen: draw the item again */

/* ---- live display ---- */
static bool             live;          /* live mode: frames from USB, slideshow stopped */
static bool             live_drawing;  /* a frame's window is open on the LCD */
static sld_live_frame_t live_cur;      /* the frame being drawn / drawn last */
static uint32_t         live_bytes;    /* data bytes of live_cur sent so far */
static uint32_t         live_fill;     /* BC1: bytes of the block row gathered in CHUNK */
static unsigned         live_strip;    /* BC1: strip to decode into next */
static uint32_t         live_t0;       /* tb_ticks() when the frame was started */
static uint32_t         live_last_rx;  /* millis() of the last page */
static uint32_t         live_deadline; /* millis() when live mode ends (timeout_ms != 0) */
static uint32_t         live_frames;   /* frames drawn since live mode began */

/* ---- write session ---- */
static bool              sess_active;
static sld_write_begin_t sess;
static uint32_t          sess_programmed;
static uint32_t          sess_last_progress;
static uint32_t          sess_t0;
static uint32_t          sess_base;     /* flash address of the data          */
static uint32_t          sess_erased;   /* video: erased up to here           */
static uint32_t          sess_limit;    /* video: end of its last slot        */

static bool time_reached(uint32_t now, uint32_t t)
{
    return (int32_t)(now - t) >= 0;
}

/* The slideshow moves on by itself (not paused over USB with interval 0, nor with SW2+SW3) */
static bool advancing(void)
{
    return interval_ms && !paused;
}

/* ------------------------------------------------------------------------ */
/* Display                                                                   */
/* ------------------------------------------------------------------------ */
static void set_shown(int slot)
{
    shown       = slot;
    draw_max_us = 0;
    vid_late    = 0;
    usbapp_set_shown(slot < 0 ? 0xFFu : (uint8_t)slot);
    usbapp_set_draw(0, 0, 0, 0);
}

/* RGB565: flash -> CHUNK -> LCD, SLIDESHOW_CHUNK bytes at a time */
static void draw_rgb565(uint32_t base, uint32_t length)
{
    for (uint32_t off = 0; off < length; off += SLIDESHOW_CHUNK) {
        uint32_t n = length - off;
        if (n > SLIDESHOW_CHUNK)
            n = SLIDESHOW_CHUNK;
        extflash_read(base + off, CHUNK, n);   /* switches SPI1 to the flash  */
        st7789_write_pixels(CHUNK, n);         /* ... and back to the LCD     */
    }
}

/* Decode one block row of a BC1-family picture `w` pixels wide (format: sld_block_w != 0)
 * into strips and send each by DMA while the next one is decoded. *strip: the strip to
 * decode into next (alternates). Decoding into a strip only starts after the DMA that sent
 * it before has finished, because each write_pixels_async waits for the previous one. */
static void bc1_send_row(uint16_t format, const uint8_t *row, uint32_t w, unsigned *strip)
{
    const uint32_t bw     = sld_block_w(format);
    const uint32_t halves = sld_block_h(format) / 4u;

    for (uint32_t half = 0; half < halves; half++) {
        uint16_t *s = bc1_strip[*strip];
        if (bw == 4u)
            bc1_decode_row(row, w / 4u, s, w);
        else
            bc1w_decode_rows(row, w / 8u, sld_block_bytes(format), half, s, w);
        st7789_write_pixels_async((const uint8_t *)s, w * 4u * 2u);
        *strip ^= 1u;
    }
}

/* BC1 family: read a few block rows, then decode each into strips while the previous strip
 * is on its way to the LCD. The next flash read waits for that DMA (SPI1 is shared). */
static void draw_bc1(uint32_t base, uint16_t format)
{
    const uint32_t row_bytes = LCD_W / sld_block_w(format) * sld_block_bytes(format);
    const uint32_t rows      = LCD_H / sld_block_h(format);
    const uint32_t batch     = SLIDESHOW_CHUNK / row_bytes;
    unsigned       cur       = 0;

    for (uint32_t r0 = 0; r0 < rows; r0 += batch) {
        uint32_t n = rows - r0 < batch ? rows - r0 : batch;
        extflash_read(base + r0 * row_bytes, CHUNK, n * row_bytes);
        for (uint32_t i = 0; i < n; i++)
            bc1_send_row(format, CHUNK + i * row_bytes, LCD_W, &cur);
    }
}

/* One picture: a still image, or frame `frame` of a video (BC1). Returns the time in us. */
static uint32_t draw_picture(const sld_header_t *h, uint32_t frame)
{
    uint32_t t0   = tb_ticks();
    uint32_t pic  = sld_image_length(h->format, h->width, h->height);
    uint32_t base = slots_data_addr(h) + frame * pic;

    probe_draw(1);
    st7789_begin_write(0, 0, LCD_W, LCD_H);
    if (sld_is_raw(h->format))
        draw_rgb565(base, pic);
    else
        draw_bc1(base, h->format);
    st7789_end_write();
    probe_draw(0);

    uint32_t us = tb_elapsed_us(t0);
    if (us > draw_max_us)
        draw_max_us = us;
    usbapp_set_draw(us, draw_max_us, (uint16_t)frame, vid_late);
    return us;
}

/* Puts item `first` on screen: a still is drawn, a video starts at frame 0. */
static void show_item(unsigned first)
{
    const sld_header_t *h = slots_header(first);

    disp   = DISP_SLIDES;
    redraw = false;
    set_shown((int)first);
    manual      = false;
    next_change = millis() + interval_ms;
    if (sld_is_video(h->format)) {
        vid_t0     = millis();
        vid_frame  = 0;
        vid_passes = 0;
        printf("play slot %u: video, %u frames x %u \"%s\"\r\n", first, h->frames,
               sld_loops(h), h->name);
        return; /* display_poll draws frame 0 right away */
    }
    uint32_t us = draw_picture(h, 0);
    printf("show slot %u format %u \"%s\": %u us\r\n", first, h->format, h->name,
           (unsigned)us);
}

/* Next displayable item after slot `after` (wraps; may return `after` itself) */
static int next_displayable(int after)
{
    for (unsigned i = 1; i <= SLD_TOTAL_SLOTS; i++) {
        unsigned s = (unsigned)(after + (int)i) % SLD_TOTAL_SLOTS;
        if (slots_displayable(s))
            return (int)s;
    }
    return -1;
}

/* Previous displayable item before slot `before` (wraps; may return `before` itself) */
static int prev_displayable(int before)
{
    for (unsigned i = 1; i <= SLD_TOTAL_SLOTS; i++) {
        unsigned s = (unsigned)(before + (int)(SLD_TOTAL_SLOTS - i)) % SLD_TOTAL_SLOTS;
        if (slots_displayable(s))
            return (int)s;
    }
    return -1;
}

/* Video on screen: draw the frame that is due; after the last one, advance or loop.
 * Frames are paced from the video's start, never skipped: if drawing is slower than the
 * frame period the video plays slower (counted in `late`). Returns the idle hint. */
static uint32_t video_poll(const sld_header_t *h, int next, uint32_t now)
{
    uint32_t due = vid_t0 + (uint32_t)(((uint64_t)vid_frame * h->frame_us) / 1000u);
    if (!time_reached(now, due))
        return due - now;
    if (vid_frame >= h->frames) {
        unsigned loops = sld_loops(h);
        vid_passes++;
        if (advancing() && next >= 0 && next != shown &&
            loops != SLD_LOOPS_FOREVER && vid_passes >= loops &&
            (!manual || time_reached(now, next_change))) {
            show_item((unsigned)next);
            return 0;
        }
        vid_t0    = now; /* loop */
        vid_frame = 0;
        due       = now;
    }
    if ((uint64_t)(now - due) * 1000u >= h->frame_us)
        vid_late++;
    draw_picture(h, vid_frame);
    vid_frame++;
    return 0;
}

/* Returns the idle hint: ms until the display needs attention again */
static uint32_t display_poll(void)
{
    uint32_t now   = millis();
    int      first = next_displayable(shown);

    if (redraw) { /* after the menu: the item that was on screen, from its start */
        redraw = false;
        if (shown >= 0 && slots_displayable((unsigned)shown)) {
            show_item((unsigned)shown);
            return 0;
        }
        disp = DISP_NONE;
    }
    if (first >= 0) {
        if (disp != DISP_SLIDES || shown < 0 || !slots_displayable((unsigned)shown)) {
            show_item((unsigned)first); /* start, or the current one was deleted/overwritten */
            return 0;
        }
        const sld_header_t *h = slots_header((unsigned)shown);
        if (sld_is_video(h->format))
            return video_poll(h, first, now);
        if (!advancing())
            return IDLE_FOREVER; /* paused */
        if (!time_reached(now, next_change))
            return next_change - now;
        if (first != shown) {
            show_item((unsigned)first);
        } else {
            manual      = false;
            next_change = now + interval_ms;
        }
        return 0;
    }

    /* Nothing in the external flash: the built-in image, drawn once */
    if (disp != DISP_FALLBACK) {
        disp = DISP_FALLBACK;
        set_shown(-1);
        probe_draw(1);
        if ((uint32_t)(image_builtin_end - image_builtin) == IMAGE_BYTES)
            st7789_draw_bitmap(0, 0, LCD_W, LCD_H, image_builtin);
        else
            st7789_fill(RGB565_BLACK); /* image.bin built for another LCD size (build.ninja) */
        probe_draw(0);
        return 0;
    }
    return IDLE_FOREVER;
}

/* ------------------------------------------------------------------------ */
/* Live display (LIVE_FRAME)                                                 */
/* ------------------------------------------------------------------------ */
/* Ends the open window (waits for the DMA of the last strip) */
static void live_close_window(void)
{
    if (!live_drawing)
        return;
    st7789_end_write();
    probe_draw(0);
    live_drawing  = false;
    live_deadline = millis() + live_cur.timeout_ms;
}

/* Back to the slideshow: the item on screen (or the built-in image) is drawn again.
 * Also drops a frame accepted but not started yet, and its data. */
static void live_leave(void)
{
    if (sess_active)
        return; /* no live display during a write session: the pages are the session's */
    live_close_window();
    usbapp_live_stop();
    if (!live)
        return;
    live = false;
    usbapp_set_live(false);
    usbapp_set_shown(shown < 0 ? 0xFFu : (uint8_t)shown);
    usbapp_set_draw(0, 0, 0, 0);
    redraw = true;
    printf("live: end after %u frame(s)\r\n", (unsigned)live_frames);
}

static void live_start_frame(const sld_live_frame_t *f)
{
    if (!live) {
        menu_close();
        live        = true;
        live_frames = 0;
        draw_max_us = 0;
        usbapp_set_live(true);
        usbapp_set_shown(SLD_SHOWN_LIVE);
        usbapp_set_draw(0, 0, 0, 0);
        printf("live: start\r\n");
    }
    live_cur     = *f;
    live_drawing = true;
    live_bytes   = 0;
    live_fill    = 0;
    live_strip   = 0;
    live_t0      = tb_ticks();
    live_last_rx = millis();
    probe_draw(1);
    st7789_begin_write(f->x, f->y, f->w, f->h);
}

/* BC1 family: gather each block row in CHUNK, decode it into strips, send them by DMA while
 * the next row arrives (the same strip pair as draw_bc1). */
static void live_feed_bc1(const uint8_t *p, uint32_t n)
{
    const uint16_t format    = live_cur.format;
    const uint32_t row_bytes = live_cur.w / sld_block_w(format) * sld_block_bytes(format);

    while (n) {
        uint32_t c = row_bytes - live_fill;
        if (c > n)
            c = n;
        for (uint32_t i = 0; i < c; i++)
            CHUNK[live_fill + i] = p[i];
        live_fill += c;
        p += c;
        n -= c;
        if (live_fill == row_bytes) {
            bc1_send_row(format, CHUNK, live_cur.w, &live_strip);
            live_fill = 0;
        }
    }
}

/* Returns true while live mode owns the display (*idle: the idle hint) */
static bool live_poll(uint32_t *idle)
{
    if (!live_drawing) {
        sld_live_frame_t f;
        if (usbapp_live_take(&f)) {
            live_start_frame(&f);
        } else {
            if (!live)
                return false;
            uint32_t now = millis();
            if (usbapp_bus_suspended() ||
                (live_cur.timeout_ms && time_reached(now, live_deadline))) {
                live_leave(); /* unplugged, or the host stopped sending */
                return false;
            }
            *idle = live_cur.timeout_ms ? live_deadline - now : IDLE_FOREVER;
            return true;
        }
    }

    /* Drawing: send every page that has arrived */
    uint16_t       len;
    const uint8_t *page;
    while ((page = usbapp_peek_page(&len)) != 0) {
        if (sld_block_w(live_cur.format))
            live_feed_bc1(page, len);
        else
            st7789_write_pixels(page, len); /* blocking: the page is free afterwards */
        usbapp_release_page(len);
        live_bytes += len;
        live_last_rx = millis();
        if (live_bytes >= live_cur.length) {
            live_close_window();
            uint32_t us = tb_elapsed_us(live_t0);
            if (us > draw_max_us)
                draw_max_us = us;
            live_frames++;
            usbapp_set_draw(us, draw_max_us, (uint16_t)live_frames, 0);
            *idle = 0;
            return true;
        }
    }
    if ((uint32_t)(millis() - live_last_rx) > LIVE_STALL_MS) {
        printf("live: frame stalled at %u of %u bytes\r\n", (unsigned)live_bytes,
               (unsigned)live_cur.length);
        live_close_window();
        usbapp_live_stop();
        usbapp_live_frame_error();
    }
    *idle = 0;
    return true;
}

bool app_live(void)
{
    return live;
}

/* ------------------------------------------------------------------------ */
/* Write session                                                             */
/* ------------------------------------------------------------------------ */
static void session_end(uint8_t state, uint8_t err)
{
    usbapp_rx_stop();
    usbapp_set_state(state, err);
    sess_active = false;
}

static void session_begin(const sld_write_begin_t *b)
{
    sess            = *b;
    sess_active     = true;
    sess_programmed = 0;
    sess_t0         = millis();
    sess_base       = slot_base(b->slot) + SLD_DATA_OFFSET;
    sess_erased     = slot_base(b->slot);
    sess_limit      = slot_base(b->slot + sld_span(b->length));
    printf("write slot %u: format %u, %u bytes \"%.32s\" - erasing\r\n", b->slot, b->format,
           (unsigned)b->length, b->name);

    if (!slots_prepare(b)) {
        printf("  erase failed\r\n");
        session_end(SLD_ST_ERROR, SLD_ERR_ERASE);
        return;
    }
    sess_last_progress = millis();
    printf("  erased in %u ms, receiving\r\n", (unsigned)(sess_last_progress - sess_t0));
    usbapp_rx_start(b->slot, b->length);
}

static void session_poll(void)
{
    uint8_t st = usbapp_state();
    if (st == SLD_ST_ERROR) {          /* set by the ISR (e.g. overrun): keep its error code */
        usbapp_rx_stop();
        sess_active = false;
        return;
    }
    if (st != SLD_ST_RECEIVING) {
        session_end(SLD_ST_ERROR, SLD_ERR_ABORTED);
        return;
    }

    uint16_t       len;
    const uint8_t *page = usbapp_peek_page(&len);
    if (page) {
        uint32_t addr = sess_base + sess_programmed;
        /* Erase the blocks ahead of the data (USB is held off by NAK meanwhile) */
        if (!slots_erase_ahead(&sess_erased, addr + len, sess_limit)) {
            printf("  erase failed at %08lx\r\n", (unsigned long)sess_erased);
            session_end(SLD_ST_ERROR, SLD_ERR_ERASE);
            return;
        }
        if (!extflash_program_page(addr, page, len)) {
            printf("  program failed at %u\r\n", (unsigned)sess_programmed);
            session_end(SLD_ST_ERROR, SLD_ERR_PROGRAM);
            return;
        }
        sess_programmed += len;
        usbapp_release_page(len);
        sess_last_progress = millis();
    } else if ((uint32_t)(millis() - sess_last_progress) > SESSION_TIMEOUT_MS) {
        printf("  timeout at %u bytes\r\n", (unsigned)sess_programmed);
        session_end(SLD_ST_ERROR, SLD_ERR_ABORTED);
        return;
    }

    if (sess_programmed == sess.length) {
        uint32_t crc;
        usbapp_set_state(SLD_ST_VERIFYING, SLD_ERR_NONE);
        bool ok = slots_commit(&sess, CHUNK, SLIDESHOW_CHUNK, &crc);
        usbapp_rx_stop();
        usbapp_set_state(ok ? SLD_ST_DONE : SLD_ST_ERROR, ok ? SLD_ERR_NONE : SLD_ERR_CRC);
        sess_active = false;
        printf("  %s in %u ms (crc %08lx, expected %08lx)\r\n", ok ? "done" : "VERIFY FAILED",
               (unsigned)(millis() - sess_t0), (unsigned long)crc, (unsigned long)sess.crc32);
        if (ok && slots_displayable(sess.slot))
            show_item(sess.slot); /* show what was just written */
    }
}

/* ------------------------------------------------------------------------ */
/* Flash read test: re-read every stored item `rounds` times, compare CRCs   */
/* ------------------------------------------------------------------------ */
static void run_verify(unsigned rounds)
{
    sld_verify_t r   = { .first_bad = SLD_NO_SLOT, .rounds = (uint8_t)(rounds > 255u ? 255u : rounds) };
    uint32_t     total = 0;

    rounds = r.rounds;
    for (unsigned s = 0; s < SLD_TOTAL_SLOTS; s++) {
        const sld_header_t *h = slots_header(s);
        if (h) {
            r.items++;
            total += h->length;
        }
    }
    total *= rounds;
    usbapp_set_progress(total, 0);
    printf("verify: %u item(s), %u round(s), %u bytes\r\n", r.items, rounds, (unsigned)total);

    uint32_t t0 = millis();
    for (unsigned round = 0; round < rounds; round++) {
        for (unsigned s = 0; s < SLD_TOTAL_SLOTS; s++) {
            const sld_header_t *h = slots_header(s);
            if (!h)
                continue;
            uint32_t base = slots_data_addr(h), crc = 0;
            for (uint32_t off = 0; off < h->length; off += SLIDESHOW_CHUNK) {
                uint32_t n = h->length - off;
                if (n > SLIDESHOW_CHUNK)
                    n = SLIDESHOW_CHUNK;
                extflash_read(base + off, CHUNK, n);
                crc = crc32_update(crc, CHUNK, n);
                r.bytes += n;
                if ((r.bytes & 0xFFFFu) < n) /* about every 64KB */
                    usbapp_set_progress(total, r.bytes);
            }
            if (crc != h->crc32) {
                if (r.bad < 255u)
                    r.bad++;
                if (r.first_bad == SLD_NO_SLOT)
                    r.first_bad = (uint8_t)s;
                printf("  slot %u: CRC %08lx, expected %08lx\r\n", s, (unsigned long)crc,
                       (unsigned long)h->crc32);
            }
        }
    }
    r.ms = millis() - t0;
    usbapp_set_progress(total, r.bytes);
    usbapp_set_verify(&r);
    usbapp_set_state(r.bad ? SLD_ST_ERROR : SLD_ST_DONE, r.bad ? SLD_ERR_CRC : SLD_ERR_NONE);
    printf("verify: %u bad, %u ms\r\n", r.bad, (unsigned)r.ms);

    /* The display was stopped meanwhile: start the current item again */
    if (shown >= 0 && slots_displayable((unsigned)shown))
        show_item((unsigned)shown);
    else
        disp = DISP_NONE;
}

/* ------------------------------------------------------------------------ */
/* Commands from USB                                                         */
/* ------------------------------------------------------------------------ */
static void handle_cmd(const usbapp_cmd_t *c)
{
    if (c->cmd != USBAPP_CMD_NONE)
        live_leave(); /* every command ends live mode (LIVE_END only does that) */

    switch (c->cmd) {
    case USBAPP_CMD_BEGIN:
        session_begin(&c->begin);
        break;

    case USBAPP_CMD_ABORT: {
        uint8_t st = usbapp_state();
        if (st == SLD_ST_ERASING || st == SLD_ST_RECEIVING || st == SLD_ST_VERIFYING) {
            printf("  aborted\r\n");
            session_end(SLD_ST_ERROR, SLD_ERR_ABORTED);
        } else {
            usbapp_rx_stop();          /* idle / done / error: keep the reported state */
            sess_active = false;
        }
        break;
    }

    case USBAPP_CMD_DELETE:
        printf("delete slot %u (item at slot %d)\r\n", c->slot, slots_owner(c->slot));
        if (!slots_delete(c->slot))
            printf("  erase failed\r\n");
        break; /* display_poll() moves on if it was on screen */

    case USBAPP_CMD_SHOW: {
        int o = slots_owner(c->slot); /* any slot of an item shows that item */
        if (o >= 0 && slots_displayable((unsigned)o))
            show_item((unsigned)o);
        break;
    }

    case USBAPP_CMD_VERIFY:
        run_verify(c->value);
        break;

    case USBAPP_CMD_LIVE_END:
        break; /* done above */

    case USBAPP_CMD_BOOTLOADER:
        printf("restart into the bootloader\r\n");
        bootreq_enter(); /* does not return */
        break;

    case USBAPP_CMD_INTERVAL:
        interval_ms = c->value;
        usbapp_set_interval(interval_ms);
        manual      = false;
        next_change = millis() + interval_ms;
        printf("slideshow interval %u ms\r\n", (unsigned)interval_ms);
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------------ */
/* Push switches SW2 / SW3 (main.c)                                          */
/* ------------------------------------------------------------------------ */
void app_step(int dir)
{
    if (sess_active || live || disp != DISP_SLIDES)
        return; /* writing, or nothing stored (built-in image) */
    int to = dir < 0 ? prev_displayable(shown) : next_displayable(shown);
    if (to < 0)
        return;
    show_item((unsigned)to);
    manual      = true;
    next_change = millis() + SLIDESHOW_MANUAL_MS;
    printf("  %s (stays %u ms)\r\n", dir < 0 ? "previous" : "next",
           (unsigned)SLIDESHOW_MANUAL_MS);
}

void app_toggle_pause(void)
{
    if (sess_active || live || disp != DISP_SLIDES)
        return; /* no slideshow on screen: nothing to stop */
    app_set_paused(!paused);
}

bool app_paused(void)
{
    return paused;
}

void app_set_paused(bool on)
{
    paused = on;
    if (!paused) /* the item on screen gets its full time again */
        next_change = millis() + (manual ? SLIDESHOW_MANUAL_MS : interval_ms);
    printf("slideshow %s\r\n", paused ? "paused" : "resumed");
}

/* ------------------------------------------------------------------------ */
/* Settings menu (menu.c)                                                    */
/* ------------------------------------------------------------------------ */
bool app_open_menu(void)
{
    if (sess_active || live || menu_active())
        return false; /* not while writing, nor during the live display */
    printf("settings menu\r\n");
    menu_open();
    return true;
}

void app_menu_closed(void)
{
    redraw = true; /* display_poll() draws the item on screen again */
}

uint16_t *app_scratch(uint32_t *bytes)
{
    *bytes = sizeof(bc1_strip);
    return &bc1_strip[0][0];
}

bool app_flash_ok(void)
{
    return flash_ok;
}

unsigned app_item_count(void)
{
    unsigned n = 0;
    for (unsigned s = 0; flash_ok && s < SLD_TOTAL_SLOTS; s++)
        if (slots_header(s))
            n++;
    return n;
}

/* ------------------------------------------------------------------------ */
void app_init(bool ok, uint32_t jedec)
{
    flash_ok = ok;
    usbapp_set_info(ok, jedec, LCD_W, LCD_H);
    usbapp_set_interval(interval_ms);
    if (flash_ok) {
        slots_scan();
        unsigned items = 0;
        for (unsigned i = 0; i < SLD_TOTAL_SLOTS; i++) {
            const sld_header_t *h = slots_header(i);
            if (h) {
                printf("slot %u: format %u %ux%u %u bytes, %u slot(s) \"%s\"\r\n", i, h->format,
                       h->width, h->height, (unsigned)h->length, h->span, h->name);
                items++;
            }
        }
        printf("%u item(s), %u slots\r\n", items, (unsigned)SLD_TOTAL_SLOTS);
    } else {
        usbapp_set_state(SLD_ST_ERROR, SLD_ERR_NO_FLASH);
    }
}

uint32_t app_poll(void)
{
    usbapp_cmd_t c;
    if (usbapp_take_cmd(&c)) {
        menu_close(); /* the command's display wins over the menu */
        handle_cmd(&c);
        return 0;
    }
    if (sess_active) {
        session_poll();
        return 0; /* display paused during a write session; never sleep in one */
    }
    uint32_t idle;
    if (live_poll(&idle))
        return idle; /* live frames own the display: no menu, no slideshow */
    if (menu_active())
        return menu_poll();
    return display_poll();
}
