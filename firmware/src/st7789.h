#ifndef ST7789_H
#define ST7789_H

#include <stdint.h>
#include <stdbool.h>

/* ST7789 or ILI9341, see LCD_CONTROLLER in config.h. Screen coordinates, LCD_W x LCD_H.
 * spibus_init() must have been called first (SPI1 + pins). */
void st7789_init(void);
void st7789_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

/* RGB565 colors */
#define RGB565_BLACK 0x0000u
#define RGB565_RED   0xF800u
#define RGB565_GREEN 0x07E0u
#define RGB565_BLUE  0x001Fu
#define RGB565_WHITE 0xFFFFu

void st7789_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);
void st7789_fill(uint16_t color); /* whole screen */

/* Stream a raw RGB565 big-endian bitmap (w*h*2 bytes) to the LCD as-is.
 * src must be 4-byte aligned (it is read 32 bits at a time). */
void st7789_draw_bitmap(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint8_t *src);

/* Piecewise drawing (e.g. from external flash through an SRAM buffer):
 *   st7789_begin_write(window) ; st7789_write_pixels(chunk) ... ; st7789_end_write()
 * Other SPI devices may be used between the calls (CS is released meanwhile and the next
 * write continues with RAMWRC). */
void st7789_begin_write(uint16_t x, uint16_t y, uint16_t w, uint16_t h);
void st7789_write_pixels(const uint8_t *src, uint32_t nbytes); /* src 4-byte aligned */
/* Like st7789_write_pixels, but returns while DMA sends (SRAM src, nbytes <= 65535; otherwise
 * it falls back to the blocking call). src must stay untouched until the transfer is over:
 * the next write, st7789_end_write() or any other use of SPI1 waits for it. */
void st7789_write_pixels_async(const uint8_t *src, uint32_t nbytes);
void st7789_end_write(void);

/* Orientation: false = LCD_MADCTL, true = turned by 180 degrees (LCD_MADCTL_FLIP and its
 * offsets, config.h). Takes effect for what is drawn next; redraw the whole screen after it. */
void st7789_set_flip(bool on);
bool st7789_flipped(void);

/* Hardware vertical scroll.
 * define: top fixed area / scroll area / bottom fixed area, tfa+vsa+bfa = 320 (frame memory lines,
 *         ST7789 and ILI9341)
 * start : frame-memory line shown at the top of the scroll area (enters scroll mode).
 * off   : NORON (back to normal display mode) and scroll start 0. */
void st7789_vscroll_define(uint16_t tfa, uint16_t vsa, uint16_t bfa);
void st7789_vscroll_start(uint16_t line);
void st7789_vscroll_off(void);

/* Name of the compiled-in pixel transfer mode (polling / DMA variants). */
const char *st7789_xfer_mode(void);

#endif /* ST7789_H */
