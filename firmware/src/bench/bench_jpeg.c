/*
 * bench_jpeg.c - one TJpgDec build variant + its benchmark driver.
 *
 * build.ninja compiles this file several times with different
 *   -DJD_FASTDECODE=n -DBENCH_JPEG_FN=bench_jpeg_xxx  (and -Os / -O2),
 * so every variant gets its own private copy of the decoder (tjpgd.c is #included).
 */
#include "bench.h"
#include "spibus.h"
#include "st7789.h"
#include "timebase.h"
#include "crc32.h"

#ifndef BENCH_JPEG_FN
#error "BENCH_JPEG_FN must be defined"
#endif

/* Give the decoder's public functions per-variant names (bench_jpeg_l1s_prepare, ...) */
#define BJ_CAT2(a, b) a##b
#define BJ_CAT(a, b)  BJ_CAT2(a, b)
#define jd_prepare    BJ_CAT(BENCH_JPEG_FN, _prepare)
#define jd_decomp     BJ_CAT(BENCH_JPEG_FN, _decomp)

#include "tjpgd.c"

#define RC_DBUF_SMALL 100

typedef struct {
    const bench_jpeg_job_t *job;
    uint32_t                pos;
    uint32_t                npix;
    uint32_t                crc;
    unsigned                cur;      /* display: next dbuf to fill   */
    int                     dma_busy; /* display: a DMA is in flight */
    int                     err;
} jdev_t;

static size_t in_func(JDEC *jd, uint8_t *buf, size_t n)
{
    jdev_t  *d    = (jdev_t *)jd->device;
    uint32_t left = d->job->len - d->pos;

    if (n > left)
        n = left;
    if (buf)
        bench_copy(buf, d->job->src + d->pos, n);
    d->pos += n;
    return n;
}

static int out_func(JDEC *jd, void *bitmap, JRECT *r)
{
    jdev_t  *d = (jdev_t *)jd->device;
    uint32_t w = (uint32_t)(r->right - r->left + 1u);
    uint32_t h = (uint32_t)(r->bottom - r->top + 1u);
    uint32_t n = w * h * 2u;

    d->npix += w * h;

    switch (d->job->mode) {
    case BENCH_VERIFY:
        d->crc = crc32_update(d->crc, bitmap, n);
        break;

    case BENCH_DISPLAY: {
        if (n > d->job->dbuf_size) {
            d->err = RC_DBUF_SMALL;
            return 0;
        }
        /* The work buffer is reused by the next MCU while DMA runs: copy it out first */
        uint8_t *b = d->job->dbuf[d->cur];
        bench_copy(b, bitmap, n);
        if (d->dma_busy) {
            spibus_dma_tx_wait();
            st7789_end_write();
        }
        st7789_begin_write(r->left, r->top, (uint16_t)w, (uint16_t)h); /* CASET/RASET/RAMWR */
        spibus_dma_tx_start(b, n, 1);
        d->dma_busy = 1;
        d->cur ^= 1u;
        break;
    }

    default: /* BENCH_DECODE: output discarded */
        break;
    }
    return 1;
}

void BENCH_JPEG_FN(const bench_jpeg_job_t *job, bench_jpeg_res_t *res)
{
    JDEC   jd  = { 0 };
    jdev_t dev = { .job = job };

    uint32_t t0 = tb_ticks();
    JRESULT  rc = jd_prepare(&jd, in_func, job->pool, job->pool_size, &dev);
    if (rc == JDR_OK) {
        res->pool_used = job->pool_size - (uint32_t)jd.sz_pool;
        rc             = jd_decomp(&jd, out_func, 0);
    }
    if (dev.dma_busy) {
        spibus_dma_tx_wait();
        st7789_end_write();
    }
    res->us = tb_elapsed_us(t0);

    res->rc   = dev.err ? dev.err : (int)rc;
    res->npix = dev.npix;
    res->crc  = dev.crc;
    res->w    = jd.width;
    res->h    = jd.height;
    res->msx  = jd.msx;
    res->msy  = jd.msy;
}
