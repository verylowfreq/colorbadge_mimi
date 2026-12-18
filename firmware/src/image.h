#ifndef IMAGE_H
#define IMAGE_H

#include <stdint.h>

/* Built-in picture: raw RGB565 big-endian, LCD_W x LCD_H, in the non-zero-wait flash area
 * (section .nzw_image @ 0x08010000, see src/image_data.S and the linker script). Its size
 * comes from `image_size` in build.ninja; app.c draws it only when it matches the LCD. */
extern const uint8_t image_builtin[];
extern const uint8_t image_builtin_end[];

#endif /* IMAGE_H */
