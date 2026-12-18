/*
 * st7789.c - minimal ST7789 / ILI9341 driver on the shared SPI1 (see spibus.c), TX only
 *
 * Both controllers use the same MIPI DCS commands for drawing (CASET/RASET/RAMWR/RAMWRC,
 * MADCTL, COLMOD, VSCRDEF/VSCSAD); only the init sequence differs (LCD_CONTROLLER in
 * config.h). Coordinates are screen coordinates (0..LCD_W-1, 0..LCD_H-1), shifted into the
 * frame memory by LCD_X/Y_OFFSET.
 *
 * Pixel streaming is selected at compile time (config.h):
 *   LCD_USE_DMA = 0 : CPU polling (TXE wait per byte)
 *   LCD_USE_DMA = 1 : DMA1 Channel3 (SPI1_TX). API stays blocking; the gain is
 *                     back-to-back bytes on the bus instead of per-byte polling.
 *     LCD_DMA_DIRECT_FLASH = 1 : bitmaps in internal flash are DMA'd directly
 *     LCD_DMA_DIRECT_FLASH = 0 : CPU copies internal flash -> SRAM ping-pong buffers,
 *                                DMA sends one buffer while the other is filled
 *     Data already in SRAM is always DMA'd directly.
 * Commands and their short parameters are always sent by polling.
 * Every public function selects the LCD on the shared bus first.
 *
 * Orientation: LCD_MADCTL and LCD_X/Y_OFFSET (config.h); st7789_set_flip() switches to the
 * 180-degree turned LCD_MADCTL_FLIP / LCD_X/Y_OFFSET_FLIP at run time (settings menu).
 *
 * Chip select: CS (PB0) is low from the first command of a transaction to its end. When the
 * flash takes the bus in the middle of a piecewise write (begin_write ... end_write),
 * spibus_select() raises CS; the next write_pixels lowers it again and sends RAMWRC (3Ch),
 * which continues the memory write right after the last pixel written.
 */
#include <stdbool.h>
#include "st7789.h"
#include "config.h"
#include "spibus.h"
#include "timebase.h"

#define ST7789_SWRESET 0x01
#define ST7789_SLPOUT  0x11
#define ST7789_NORON   0x13
#define ST7789_INVON   0x21
#define ST7789_DISPON  0x29
#define ST7789_CASET   0x2A
#define ST7789_RASET   0x2B
#define ST7789_RAMWR   0x2C
#define ST7789_VSCRDEF 0x33
#define ST7789_MADCTL  0x36
#define ST7789_VSCSAD  0x37
#define ST7789_RAMWRC  0x3C
#define ST7789_COLMOD  0x3A

#define PIN_HIGH(p) (LCD_GPIO->BSHR = (p))
#define PIN_LOW(p)  (LCD_GPIO->BCR = (p))

#define CS_LOW()  (LCD_CS_GPIO->BCR = LCD_CS_PIN)
#define CS_HIGH() (LCD_CS_GPIO->BSHR = LCD_CS_PIN)

static bool     in_ramwr;    /* between begin_write and end_write */
static bool     ramwr_empty; /* RAMWR sent, no pixel written since */
static uint16_t win[4];      /* window of the last RAMWR, frame-memory x0, x1, y0, y1 */
static bool     flipped;  /* turned by 180 degrees (st7789_set_flip) */
static uint16_t x_off = LCD_X_OFFSET, y_off = LCD_Y_OFFSET;

static inline void lcd_select(void)
{
    spibus_select(SPIBUS_LCD);
}

static void lcd_cmd(uint8_t cmd);
static void send_window(void);

/* Before more pixel data: if the flash used the bus since the last write (CS was released),
 * take the bus back and continue the memory write with RAMWRC. If not a single pixel was
 * written since RAMWR, the window is opened again instead: RAMWRC continues after the last
 * pixel written, which is then the end of the previous window. In the normal orientation
 * that happens to wrap to the window start, but turned by 180 degrees (MADCTL 0xA0) the
 * pictures came out shifted down and wrapped (hardware test, 2026-12-04). */
static void lcd_resume(void)
{
    if (spibus_current() != SPIBUS_LCD) {
        lcd_select();
        CS_LOW();
        if (in_ramwr) {
            if (ramwr_empty)
                send_window();
            else
                lcd_cmd(ST7789_RAMWRC);
        }
    }
    ramwr_empty = false; /* pixels follow */
}

/* ------------------------------------------------------------------------ */
/* DMA helpers                                                               */
/* ------------------------------------------------------------------------ */
#if LCD_USE_DMA

_Static_assert(LCD_DMA_BUF_SIZE >= 4 && (LCD_DMA_BUF_SIZE % 4) == 0 && LCD_DMA_BUF_SIZE <= 0xFFFF,
               "LCD_DMA_BUF_SIZE must be a multiple of 4 and <= 65535");

/* buf[0]: fill pattern source; buf[0]/buf[1]: flash bounce ping-pong (bounce mode only). */
#define LCD_DMA_NBUF (LCD_DMA_DIRECT_FLASH ? 1 : 2)
static uint32_t dma_buf_words[LCD_DMA_NBUF][LCD_DMA_BUF_SIZE / 4];
#define DMA_BUF(i) ((uint8_t *)dma_buf_words[(i)])

static inline int in_sram(const void *p)
{
    return ((uint32_t)p & 0xF0000000u) == 0x20000000u;
}

#if !LCD_DMA_DIRECT_FLASH
static void copy_words(uint32_t *dst, const uint32_t *src, uint32_t bytes)
{
    for (uint32_t i = 0; i < (bytes + 3u) / 4u; i++)
        dst[i] = src[i];
}

/* CPU reads flash into one buffer while DMA sends the other. src must be 4-byte aligned. */
static void dma_send_bounce(const uint8_t *src, uint32_t n)
{
    unsigned cur = 0;
    uint32_t c   = n > LCD_DMA_BUF_SIZE ? LCD_DMA_BUF_SIZE : n;

    copy_words(dma_buf_words[cur], (const uint32_t *)src, c);
    spibus_dma_tx_start(DMA_BUF(cur), c, 1);
    src += c;
    n -= c;

    while (n) {
        unsigned nxt = cur ^ 1u;
        uint32_t c2  = n > LCD_DMA_BUF_SIZE ? LCD_DMA_BUF_SIZE : n;

        copy_words(dma_buf_words[nxt], (const uint32_t *)src, c2); /* overlaps the running DMA */
        spibus_dma_tx_wait();
        spibus_dma_tx_start(DMA_BUF(nxt), c2, 1);
        src += c2;
        n -= c2;
        cur = nxt;
    }
    spibus_dma_tx_wait();
}
#endif /* !LCD_DMA_DIRECT_FLASH */

#endif /* LCD_USE_DMA */

/* ------------------------------------------------------------------------ */
/* Pixel streaming back-ends (DC must already be high = data)                */
/* ------------------------------------------------------------------------ */

/* Stream raw bytes as-is. src must be 4-byte aligned. */
static void stream_bytes(const uint8_t *src, uint32_t n)
{
#if LCD_USE_DMA
#if !LCD_DMA_DIRECT_FLASH
    if (!in_sram(src)) {
        dma_send_bounce(src, n);
        return;
    }
#endif
    spibus_dma_tx(src, n, 1);
#else
    /* Read 32 bits at a time (fewer accesses to the slow non-zero-wait flash).
     * Memory order == panel order, so little-endian word -> byte 0 first. */
    const uint32_t *p     = (const uint32_t *)src;
    uint32_t        words = n / 4u;

    while (words--) {
        uint32_t v = *p++;
        spibus_write((uint8_t)v);
        spibus_write((uint8_t)(v >> 8));
        spibus_write((uint8_t)(v >> 16));
        spibus_write((uint8_t)(v >> 24));
    }
    src = (const uint8_t *)p;
    for (n &= 3u; n; n--)
        spibus_write(*src++);
#endif
}

/* Send one RGB565 color npix times. */
static void stream_color(uint16_t color, uint32_t npix)
{
    uint8_t hi = color >> 8;
    uint8_t lo = (uint8_t)color;

#if LCD_USE_DMA
    uint32_t n = npix * 2u;

    if (hi == lo) {
        /* Same byte everywhere (black, white, ...): one non-incrementing source byte */
        static uint8_t one;
        one = hi;
        spibus_dma_tx(&one, n, 0);
    } else {
        /* Repeat a buffer pre-filled with the 2-byte pattern (chunks are even-sized) */
        uint8_t *b = DMA_BUF(0);
        for (uint32_t i = 0; i < LCD_DMA_BUF_SIZE; i += 2) {
            b[i]     = hi;
            b[i + 1] = lo;
        }
        while (n) {
            uint32_t c = n > LCD_DMA_BUF_SIZE ? LCD_DMA_BUF_SIZE : n;
            spibus_dma_tx(b, c, 1);
            n -= c;
        }
    }
#else
    while (npix--) {
        spibus_write(hi);
        spibus_write(lo);
    }
#endif
}

/* ------------------------------------------------------------------------ */
/* Command helpers (always polling)                                          */
/* ------------------------------------------------------------------------ */

static void lcd_cmd(uint8_t cmd)
{
    spibus_wait_idle();
    PIN_LOW(LCD_DC_PIN);
    spibus_write(cmd);
    spibus_wait_idle();
    PIN_HIGH(LCD_DC_PIN);
}

static void lcd_data(const uint8_t *d, uint32_t n)
{
    while (n--)
        spibus_write(*d++);
}

static void lcd_cmd_data(uint8_t cmd, const uint8_t *d, uint32_t n)
{
    lcd_select();
    CS_LOW();
    lcd_cmd(cmd);
    lcd_data(d, n);
    spibus_wait_idle();
    CS_HIGH();
}

static void gpio_init(void)
{
    GPIO_InitTypeDef gpio = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);

    /* Idle levels before switching pins to outputs (CS is set up by spibus_init,
     * the backlight pin by backlight_init) */
    PIN_HIGH(LCD_DC_PIN | LCD_RST_PIN);

    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_Mode  = GPIO_Mode_Out_PP;
    gpio.GPIO_Pin   = LCD_DC_PIN | LCD_RST_PIN;
    GPIO_Init(LCD_GPIO, &gpio);
}

#if LCD_CONTROLLER == LCD_ILI9341
/* ILI9341 power, VCOM, frame rate and gamma settings, sent before SLPOUT: {cmd, n, data[n]}...
 * (the common sequence of the usual ILI9341 modules; the reset values give a washed-out
 * picture). COLMOD, MADCTL and the rest follow in st7789_init(). */
static const uint8_t ili9341_init_seq[] = {
    0xEF, 3, 0x03, 0x80, 0x02,
    0xCF, 3, 0x00, 0xC1, 0x30,             /* power control B           */
    0xED, 4, 0x64, 0x03, 0x12, 0x81,       /* power on sequence control */
    0xE8, 3, 0x85, 0x00, 0x78,             /* driver timing control A   */
    0xCB, 5, 0x39, 0x2C, 0x00, 0x34, 0x02, /* power control A           */
    0xF7, 1, 0x20,                         /* pump ratio control        */
    0xEA, 2, 0x00, 0x00,                   /* driver timing control B   */
    0xC0, 1, 0x23,                         /* PWCTR1: GVDD 4.6V         */
    0xC1, 1, 0x10,                         /* PWCTR2                    */
    0xC5, 2, 0x3E, 0x28,                   /* VMCTR1: VCOMH / VCOML     */
    0xC7, 1, 0x86,                         /* VMCTR2: VCOM offset       */
    0xB1, 2, 0x00, 0x18,                   /* FRMCTR1: 79Hz             */
    0xB6, 3, 0x08, 0x82, 0x27,             /* DFUNCTR: 320 lines        */
    0xF2, 1, 0x00,                         /* 3-gamma off               */
    0x26, 1, 0x01,                         /* gamma curve 1             */
    0xE0, 15, 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, /* positive gamma */
              0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00,
    0xE1, 15, 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, /* negative gamma */
              0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F,
};

static void send_seq(const uint8_t *p, uint32_t len)
{
    const uint8_t *end = p + len;

    while (p < end) {
        uint8_t cmd = p[0], n = p[1];
        lcd_cmd_data(cmd, p + 2, n);
        p += 2u + n;
    }
}
#endif

void st7789_init(void)
{
    static const uint8_t colmod = 0x55; /* 16 bit/pixel RGB565 */
    const uint8_t        madctl = flipped ? LCD_MADCTL_FLIP : LCD_MADCTL;

    gpio_init();
    lcd_select(); /* SCK idles high (mode 3) before the reset is released */

    /* Hardware reset */
    PIN_HIGH(LCD_RST_PIN);
    delay_ms(5);
    PIN_LOW(LCD_RST_PIN);
    delay_ms(10);
    PIN_HIGH(LCD_RST_PIN);
    delay_ms(120);

    lcd_cmd_data(ST7789_SWRESET, 0, 0);
    delay_ms(150);
#if LCD_CONTROLLER == LCD_ILI9341
    send_seq(ili9341_init_seq, sizeof(ili9341_init_seq));
#endif
    lcd_cmd_data(ST7789_SLPOUT, 0, 0);
    delay_ms(120);
    lcd_cmd_data(ST7789_COLMOD, &colmod, 1);
    lcd_cmd_data(ST7789_MADCTL, &madctl, 1);
#if LCD_INVERT
    lcd_cmd_data(ST7789_INVON, 0, 0);
#endif
    lcd_cmd_data(ST7789_NORON, 0, 0);
    delay_ms(10);
    lcd_cmd_data(ST7789_DISPON, 0, 0);
    delay_ms(10);
    /* the backlight is switched on by the caller (backlight_set) */
}

/* CASET / RASET / RAMWR for `win`. The LCD must be selected with CS low. */
static void send_window(void)
{
    uint8_t buf[4];

    lcd_cmd(ST7789_CASET);
    buf[0] = win[0] >> 8; buf[1] = (uint8_t)win[0]; buf[2] = win[1] >> 8; buf[3] = (uint8_t)win[1];
    lcd_data(buf, 4);
    lcd_cmd(ST7789_RASET);
    buf[0] = win[2] >> 8; buf[1] = (uint8_t)win[2]; buf[2] = win[3] >> 8; buf[3] = (uint8_t)win[3];
    lcd_data(buf, 4);
    lcd_cmd(ST7789_RAMWR); /* waits for idle, so polled params are flushed before DMA */
}

/* Sets the address window and issues RAMWR, leaving CS asserted / DC=data. */
static void set_window_begin(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    win[0] = x0 + x_off; win[1] = x1 + x_off;
    win[2] = y0 + y_off; win[3] = y1 + y_off;

    lcd_select();
    CS_LOW();
    send_window();
    in_ramwr    = true;
    ramwr_empty = true;
}

void st7789_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    set_window_begin(x0, y0, x1, y1);
    spibus_wait_idle();
    CS_HIGH();
    in_ramwr = false;
}

void st7789_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    set_window_begin(x, y, x + w - 1u, y + h - 1u);
    stream_color(color, (uint32_t)w * h);
    spibus_wait_idle();
    CS_HIGH();
    in_ramwr = false;
}

void st7789_fill(uint16_t color)
{
    st7789_fill_rect(0, 0, LCD_W, LCD_H, color);
}

void st7789_begin_write(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    set_window_begin(x, y, x + w - 1u, y + h - 1u);
}

void st7789_write_pixels(const uint8_t *src, uint32_t nbytes)
{
    lcd_resume();
    stream_bytes(src, nbytes);
}

void st7789_write_pixels_async(const uint8_t *src, uint32_t nbytes)
{
#if LCD_USE_DMA
    if (in_sram(src) && nbytes <= 0xFFFFu) {
        lcd_resume();
        spibus_dma_tx_start(src, nbytes, 1); /* waits for the previous transfer first */
        return;
    }
#endif
    st7789_write_pixels(src, nbytes);
}

void st7789_end_write(void)
{
    lcd_select();
    spibus_wait_idle(); /* DMA TC != bus idle: wait for the last byte to shift out */
    CS_HIGH();
    in_ramwr = false;
}

void st7789_draw_bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint8_t *src)
{
    st7789_begin_write(x, y, w, h);
    stream_bytes(src, (uint32_t)w * h * 2u);
    st7789_end_write();
}

void st7789_set_flip(bool on)
{
    const uint8_t madctl = on ? LCD_MADCTL_FLIP : LCD_MADCTL;

    flipped = on;
    x_off   = on ? LCD_X_OFFSET_FLIP : LCD_X_OFFSET;
    y_off   = on ? LCD_Y_OFFSET_FLIP : LCD_Y_OFFSET;
    lcd_cmd_data(ST7789_MADCTL, &madctl, 1); /* the frame memory keeps the old picture */
}

bool st7789_flipped(void)
{
    return flipped;
}

void st7789_vscroll_define(uint16_t tfa, uint16_t vsa, uint16_t bfa)
{
    const uint8_t d[6] = { tfa >> 8, (uint8_t)tfa, vsa >> 8, (uint8_t)vsa, bfa >> 8, (uint8_t)bfa };
    lcd_cmd_data(ST7789_VSCRDEF, d, sizeof(d));
}

void st7789_vscroll_start(uint16_t line)
{
    const uint8_t d[2] = { line >> 8, (uint8_t)line };
    lcd_cmd_data(ST7789_VSCSAD, d, sizeof(d));
}

void st7789_vscroll_off(void)
{
    st7789_vscroll_start(0);
    lcd_cmd_data(ST7789_NORON, 0, 0);
}

const char *st7789_xfer_mode(void)
{
#if !LCD_USE_DMA
    return "polling";
#elif LCD_DMA_DIRECT_FLASH
    return "DMA (direct from flash)";
#else
    return "DMA (SRAM bounce buffers)";
#endif
}
