/*
 * bench.h - shared definitions of the codec benchmark firmware (ninja bench)
 * SDK-independent (stdint only).
 */
#ifndef BENCH_H
#define BENCH_H

#include <stdint.h>

typedef enum {
    BENCH_DECODE = 0, /* decode to SRAM only, output discarded                 */
    BENCH_VERIFY,     /* decode + CRC-32 of the output (not timed)             */
    BENCH_DISPLAY,    /* decode + LCD (DMA overlapped with the next decode)     */
} bench_mode_t;

/* Copy n bytes; word copies when src, dst and n are 4-byte aligned.
 * (newlib-nano memcpy copies byte by byte, which is slow from the non-zero-wait flash.) */
void bench_copy(void *dst, const void *src, uint32_t n);

/* ---- JPEG (TJpgDec) ---- */
typedef struct {
    const uint8_t *src;      /* JPEG file (non-zero-wait flash)            */
    uint32_t       len;
    bench_mode_t   mode;
    void          *pool;     /* TJpgDec work area                           */
    uint32_t       pool_size;
    uint8_t       *dbuf[2];  /* display mode: MCU ping-pong buffers (4-aligned) */
    uint32_t       dbuf_size;
} bench_jpeg_job_t;

typedef struct {
    int      rc;        /* JRESULT (0 = JDR_OK, 100 = MCU larger than dbuf_size) */
    uint32_t us;        /* jd_prepare + jd_decomp (+ LCD)              */
    uint32_t pool_used; /* bytes of the work area used                 */
    uint32_t npix;      /* pixels delivered to the output function      */
    uint32_t crc;       /* CRC-32 of the output in MCU order (verify)   */
    uint16_t w, h;
    uint8_t  msx, msy;  /* MCU size in 8x8 blocks (2x2 = 4:2:0, 1x1 = 4:4:4) */
} bench_jpeg_res_t;

typedef void (*bench_jpeg_fn)(const bench_jpeg_job_t *job, bench_jpeg_res_t *res);

/* One instance per TJpgDec build variant (src/bench/bench_jpeg.c compiled several times) */
void bench_jpeg_l0s(const bench_jpeg_job_t *job, bench_jpeg_res_t *res);  /* FASTDECODE 0, -Os */
void bench_jpeg_l1s(const bench_jpeg_job_t *job, bench_jpeg_res_t *res);  /* FASTDECODE 1, -Os */
void bench_jpeg_l2s(const bench_jpeg_job_t *job, bench_jpeg_res_t *res);  /* FASTDECODE 2, -Os */
void bench_jpeg_l1o2(const bench_jpeg_job_t *job, bench_jpeg_res_t *res); /* FASTDECODE 1, -O2 */
void bench_jpeg_l2o2(const bench_jpeg_job_t *job, bench_jpeg_res_t *res); /* FASTDECODE 2, -O2 */

#endif /* BENCH_H */
