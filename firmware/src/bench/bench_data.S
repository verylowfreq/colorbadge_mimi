/*
 * bench_data.S - embeds build/bench/bench_data.bin (tools/gen_bench.py) into the
 * non-zero-wait flash area (0x08010000), in place of the built-in slideshow image.
 */
    .section .nzw_image, "a", @progbits
    .balign 8
    .global bench_data
    .type   bench_data, @object
bench_data:
    .incbin "bench_data.bin"
    .size   bench_data, . - bench_data
