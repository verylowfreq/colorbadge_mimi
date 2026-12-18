/*
 * image_data.S - embeds build/image.bin (raw RGB565 BE, LCD_W x LCD_H) into the
 * non-zero-wait flash area. The include path for "image.bin" is given by
 * -Wa,-I,build in build.ninja.
 */
    .section .nzw_image, "a", @progbits
    .balign 4
    .global image_builtin
    .type   image_builtin, @object
image_builtin:
    .incbin "image.bin"
    .global image_builtin_end
image_builtin_end:
    .size   image_builtin, image_builtin_end - image_builtin
