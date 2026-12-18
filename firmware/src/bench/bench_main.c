/*
 * bench_main.c - codec benchmark firmware (ninja bench): JPEG (TJpgDec) and BC1 decode
 * times on the real board. Not part of the slideshow firmware.
 *
 *  - Test data (tools/gen_bench.py -> build/bench/bench_data.bin) sits in the internal
 *    non-zero-wait flash at 0x08010000, i.e. it replaces the built-in slideshow image.
 *    Decoders read it in chunks into SRAM (bench_copy), like they would read the
 *    external flash; the copy time is included and also measured separately ("io").
 *  - No USB, no interrupts: timings are SysTick (12MHz) deltas around each call.
 *  - Results go to printf. On hardware V2 printf output is disabled (PA9 is LCD DC, see
 *    main.c), so results are only visible on V1 boards with UART1 on PA9. The whole
 *    benchmark repeats forever, so a terminal opened at any time sees a complete round.
 *
 * Modes per test (see bench.h): decode only (output discarded), verify (CRC, untimed),
 * display (decode + LCD; the DMA of one block overlaps the decode of the next).
 */
#include <string.h>
#include "debug.h"
#include "config.h"
#include "timebase.h"
#include "clockguard.h"
#include "spibus.h"
#include "st7789.h"
#include "extflash.h"
#include "backlight.h"
#include "crc32.h"
#include "bench.h"

/* bc1.c compiled twice: -Os (bc1_decode_row) and -O2 (bc1_decode_row_o2) */
#include "bc1.h"
void bc1_decode_row_o2(const uint8_t *blocks, uint32_t nblk, uint16_t *dst, uint32_t stride);

#define N_DECODE  3u    /* timed decode-only runs per test  */
#define N_DISPLAY 2u    /* timed display runs per test      */
#define HOLD_MS   600u  /* keep each displayed image visible */
#define ROUND_GAP_MS 3000u

/* ---- test data table of contents (layout: tools/gen_bench.py) ---- */
#define TOC_MAGIC 0x48434E42u /* "BNCH" */
#define T_BC1     1u
#define T_JPEG    2u

typedef struct {
    uint32_t magic, version, count, total;
} toc_hdr_t;

typedef struct {
    uint8_t  type, subsampling, quality, rsv;
    uint32_t offset, length, crc; /* crc: BC1 = expected CRC-32 of the RGB565 BE output */
    uint16_t w, h;
    char     name[12];
} toc_ent_t;

_Static_assert(sizeof(toc_hdr_t) == 16 && sizeof(toc_ent_t) == 32, "toc layout");

extern const uint8_t bench_data[];

/* ---- RAM ---- */
#define POOL_SIZE 10240u /* TJpgDec work area (FASTDECODE 2 needs ~9.6KB) / BC1 strips */
static uint32_t arena[POOL_SIZE / 4];
#define MCU_BUF 512u     /* largest MCU: 16x16 RGB565 */
static uint32_t mcu_buf[2][MCU_BUF / 4];

static bool flash_ok;

/* ------------------------------------------------------------------------ */

void bench_copy(void *dst, const void *src, uint32_t n)
{
    if ((((uint32_t)dst | (uint32_t)src | n) & 3u) == 0) {
        uint32_t       *d = dst;
        const uint32_t *s = src;
        for (n /= 4u; n; n--)
            *d++ = *s++;
    } else {
        uint8_t       *d = dst;
        const uint8_t *s = src;
        while (n--)
            *d++ = *s++;
    }
}

static void print_ms(uint32_t us)
{
    printf("%3u.%02u", (unsigned)(us / 1000u), (unsigned)(us % 1000u / 10u));
}

typedef struct {
    uint32_t min, max;
} stat_t;

static void stat_add(stat_t *s, uint32_t v, int first)
{
    if (first || v < s->min)
        s->min = v;
    if (first || v > s->max)
        s->max = v;
}

/* ------------------------------------------------------------------------ */
/* BC1                                                                       */
/* ------------------------------------------------------------------------ */
typedef void (*bc1_fn)(const uint8_t *, uint32_t, uint16_t *, uint32_t);

/* One block row (4 pixel rows) at a time: copy the compressed row to SRAM, decode it
 * into strip[cur], send strip[cur] by DMA while the next row is decoded. */
static uint32_t bc1_run(const toc_ent_t *e, bc1_fn fn, bench_mode_t mode, uint32_t *crc_out)
{
    const uint8_t *src    = bench_data + e->offset;
    uint32_t       nblk   = e->w / 4u;
    uint32_t       rowlen = nblk * 8u;            /* compressed bytes per block row */
    uint32_t       strip  = (uint32_t)e->w * 4u * 2u; /* decoded bytes per block row */
    uint8_t       *in     = (uint8_t *)arena;
    uint16_t      *out[2] = { (uint16_t *)((uint8_t *)arena + 1024u),
                              (uint16_t *)((uint8_t *)arena + 1024u + strip) };
    uint32_t       crc    = 0;
    unsigned       cur    = 0;
    int            busy   = 0;

    if (rowlen > 1024u || 1024u + 2u * strip > POOL_SIZE)
        return 0;

    uint32_t t0 = tb_ticks();
    if (mode == BENCH_DISPLAY)
        st7789_begin_write(0, 0, e->w, e->h);
    for (uint32_t row = 0; row < e->h / 4u; row++) {
        bench_copy(in, src + row * rowlen, rowlen);
        fn(in, nblk, out[cur], e->w);
        if (mode == BENCH_VERIFY) {
            crc = crc32_update(crc, out[cur], strip);
        } else if (mode == BENCH_DISPLAY) {
            if (busy)
                spibus_dma_tx_wait();
            spibus_dma_tx_start(out[cur], strip, 1);
            busy = 1;
            cur ^= 1u;
        }
    }
    if (busy) {
        spibus_dma_tx_wait();
        st7789_end_write();
    }
    uint32_t us = tb_elapsed_us(t0);
    if (crc_out)
        *crc_out = crc;
    return us;
}

static void bench_bc1(const toc_ent_t *e)
{
    static const struct {
        const char *name;
        bc1_fn      fn;
    } vars[] = {
        { "-Os", bc1_decode_row },
        { "-O2", bc1_decode_row_o2 },
    };

    for (unsigned v = 0; v < sizeof(vars) / sizeof(vars[0]); v++) {
        uint32_t crc = 0;
        stat_t   dec = { 0 }, disp = { 0 };

        bc1_run(e, vars[v].fn, BENCH_VERIFY, &crc);
        for (unsigned i = 0; i < N_DECODE; i++)
            stat_add(&dec, bc1_run(e, vars[v].fn, BENCH_DECODE, 0), i == 0);
        for (unsigned i = 0; i < N_DISPLAY; i++)
            stat_add(&disp, bc1_run(e, vars[v].fn, BENCH_DISPLAY, 0), i == 0);

        printf("BC1  %-11s %6uB         %s  dec", e->name, (unsigned)e->length, vars[v].name);
        print_ms(dec.min);
        printf(" ms (max");
        print_ms(dec.max);
        printf(")  disp");
        print_ms(disp.min);
        printf(" ms  crc %08lx %s\r\n", (unsigned long)crc, crc == e->crc ? "OK" : "MISMATCH");
        delay_ms(HOLD_MS);
    }
}

/* ------------------------------------------------------------------------ */
/* JPEG                                                                      */
/* ------------------------------------------------------------------------ */
static void bench_jpeg(const toc_ent_t *e)
{
    static const struct {
        const char   *name;
        bench_jpeg_fn fn;
    } vars[] = {
        { "L0 -Os", bench_jpeg_l0s },  { "L1 -Os", bench_jpeg_l1s },
        { "L2 -Os", bench_jpeg_l2s },  { "L1 -O2", bench_jpeg_l1o2 },
        { "L2 -O2", bench_jpeg_l2o2 },
    };
    bench_jpeg_job_t job = {
        .src       = bench_data + e->offset,
        .len       = e->length,
        .pool      = arena,
        .pool_size = POOL_SIZE,
        .dbuf      = { (uint8_t *)mcu_buf[0], (uint8_t *)mcu_buf[1] },
        .dbuf_size = MCU_BUF,
    };
    uint32_t ref_crc = 0;

    for (unsigned v = 0; v < sizeof(vars) / sizeof(vars[0]); v++) {
        bench_jpeg_res_t r = { 0 };
        stat_t           dec = { 0 }, disp = { 0 };
        int              ok;

        job.mode = BENCH_VERIFY;
        vars[v].fn(&job, &r);
        ok = r.rc == 0 && r.npix == (uint32_t)e->w * e->h && r.w == e->w && r.h == e->h;
        if (v == 0)
            ref_crc = r.crc;
        uint32_t crc = r.crc, pool = r.pool_used;
        unsigned msx = r.msx, msy = r.msy;

        if (ok) {
            job.mode = BENCH_DECODE;
            for (unsigned i = 0; i < N_DECODE; i++) {
                vars[v].fn(&job, &r);
                stat_add(&dec, r.us, i == 0);
            }
            job.mode = BENCH_DISPLAY;
            for (unsigned i = 0; i < N_DISPLAY; i++) {
                vars[v].fn(&job, &r);
                stat_add(&disp, r.us, i == 0);
            }
        }

        printf("JPEG %-11s %6uB q%-3u %s %s", e->name, (unsigned)e->length, e->quality,
               msx == 2 && msy == 2 ? "420" : msx == 1 && msy == 1 ? "444" : "???",
               vars[v].name);
        if (!ok) {
            printf("  FAILED rc=%d npix=%u\r\n", r.rc, (unsigned)r.npix);
            continue;
        }
        printf("  dec");
        print_ms(dec.min);
        printf(" ms (max");
        print_ms(dec.max);
        printf(")  disp");
        print_ms(disp.min);
        printf(" ms  pool %u  crc %08lx%s\r\n", (unsigned)pool, (unsigned long)crc,
               crc == ref_crc ? "" : " (differs from L0)");
        delay_ms(HOLD_MS);
    }
}

/* ------------------------------------------------------------------------ */
/* I/O reference timings                                                     */
/* ------------------------------------------------------------------------ */
static void bench_io(void)
{
    const uint32_t total = 28800u; /* = one 240x240 BC1 image */
    uint32_t       t0;

    /* internal non-zero-wait flash -> SRAM (what the decoders pay for their input here) */
    t0 = tb_ticks();
    for (uint32_t off = 0; off < total; off += 480u)
        bench_copy(arena, bench_data + off, 480u);
    printf("io   nzw flash -> SRAM copy   %uB:", (unsigned)total);
    print_ms(tb_elapsed_us(t0));
    printf(" ms\r\n");

    /* external flash -> SRAM, switching SPI1 back to the LCD after every chunk
     * (what a decoder reading the slots would pay). Read-only. */
    if (flash_ok) {
        static const uint32_t chunks[] = { 480u, 512u, 2048u };
        for (unsigned c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
            t0 = tb_ticks();
            for (uint32_t off = 0; off < total; off += chunks[c]) {
                extflash_read(off, arena, chunks[c]);
                spibus_select(SPIBUS_LCD);
            }
            printf("io   ext flash -> SRAM %4u-byte chunks %uB:", (unsigned)chunks[c],
                   (unsigned)total);
            print_ms(tb_elapsed_us(t0));
            printf(" ms\r\n");
        }
    }

    t0 = tb_ticks();
    st7789_fill(RGB565_BLACK);
    printf("io   LCD fill (DMA, 115200B):");
    print_ms(tb_elapsed_us(t0));
    printf(" ms\r\n");
}

/* ------------------------------------------------------------------------ */

int main(void)
{
    __asm volatile("csrw 0x804, zero"); /* HPE/nesting off, as in main.c */

    SystemCoreClockUpdate();
    timebase_init(SystemCoreClock);
    clockguard_init();

    backlight_init();
    spibus_init();
    st7789_init();
    backlight_set(BL_START_LEVEL);
    uint32_t jedec = 0;
    flash_ok       = extflash_init(&jedec);

    const toc_hdr_t *hdr = (const toc_hdr_t *)bench_data;
    const toc_ent_t *ent = (const toc_ent_t *)(bench_data + sizeof(toc_hdr_t));

    for (unsigned round = 1;; round++) {
        if (clockguard_poll())
            printf("clock config repaired (%u)\r\n", (unsigned)clockguard_repairs());

        printf("\r\n=== codec bench round %u  SystemClk %u  LCD %s  ext flash %06lx%s ===\r\n",
               round, (unsigned)SystemCoreClock, st7789_xfer_mode(), (unsigned long)jedec,
               flash_ok ? "" : " (not found)");
        if (hdr->magic != TOC_MAGIC) {
            printf("bench data missing at %p (flash build/bench/bench_nzw.bin to 0x08010000)\r\n",
                   bench_data);
            delay_ms(ROUND_GAP_MS);
            continue;
        }

        bench_io();
        for (unsigned i = 0; i < hdr->count; i++) {
            if (ent[i].type == T_BC1)
                bench_bc1(&ent[i]);
            else if (ent[i].type == T_JPEG)
                bench_jpeg(&ent[i]);
        }
        printf("=== round %u done ===\r\n", round);
        delay_ms(ROUND_GAP_MS);
    }
}
