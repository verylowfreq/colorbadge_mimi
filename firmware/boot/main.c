/*
 * main.c - CAT Bootloader 2 for the CH32V203K8 (4KB at 0x08000000, application at 0x08001000).
 *
 * Successor of CATBootloader 1 (TinyUSB, 16KB): no TinyUSB, no WCH SDK, polled USB (usb.c).
 * The memory map, the entry conditions and the USB protocol are in catboot_proto.h.
 *
 * Boot decision, right after reset (HSI 8MHz, nothing else touched):
 *   BKP mark / PA0 low / no application / second NRST reset within 500ms -> bootloader,
 *   otherwise everything touched is put back and the application's _start (0x00001000) runs.
 * Bootloader mode: SYSCLK = USBCLK = 48MHz (HSI x6), waits for the host for ever (no timeout),
 * blinks the LCD backlight (PA3). It leaves only with RESET, a reset or a power cycle.
 *
 * Protection: erase/write only inside [CATBOOT_APP_START, CATBOOT_FLASH_END); read/CRC only
 * inside the user flash. The factory bootloader / option bytes are never addressed (the
 * system-area program bit, FLASH_CTLR bit 29, is never set).
 */
#include <stdint.h>
#include <stdbool.h>
#include "ch32v203_regs.h"
#include "catboot_proto.h"
#include "usb.h"

#ifndef BOOT_DOUBLE_RESET
#define BOOT_DOUBLE_RESET 1 /* two NRST resets within CATBOOT_DOUBLE_RESET_MS */
#endif
#ifndef BOOT_LED
#define BOOT_LED 1          /* blink PA3 (LCD backlight) in bootloader mode */
#endif

/* ---- Registers not in ch32v203_regs.h ---- */
#define RCC_RSTSCKR     REG32(RCC_BASE + 0x24)
#define RSTSCKR_RMVF    (1u << 24)
#define RSTSCKR_PINRSTF (1u << 26)
#define RSTSCKR_FLAGS   0xFC000000u /* PIN, POR, SFT, IWDG, WWDG, LPWR reset flags */
#define RCC_BKPEN       (1u << 27)
#define RCC_PWREN       (1u << 28)
#define PWR_CTLR        REG32(0x40007000u)
#define PWR_DBP         (1u << 8)
#define BKP_DATAR10     REG32(CATBOOT_BKP_DATAR10)
#define PFIC_CFGR       REG32(0xE000E048u)
#define PFIC_KEY_RESET  0xBEEF0080u /* NVIC_KEY3 | SYSRESET */

#define FLASH_BASE_R    0x40022000u
#define FLASH_KEYR      REG32(FLASH_BASE_R + 0x04)
#define FLASH_STATR     REG32(FLASH_BASE_R + 0x0C)
#define FLASH_CTLR      REG32(FLASH_BASE_R + 0x10)
#define FLASH_ADDR      REG32(FLASH_BASE_R + 0x14)
#define FLASH_MODEKEYR  REG32(FLASH_BASE_R + 0x24)
#define FLASH_KEY1      0x45670123u
#define FLASH_KEY2      0xCDEF89ABu
#define CTLR_STRT       (1u << 6)
#define CTLR_LOCK       (1u << 7)
#define CTLR_FLOCK      (1u << 15)
#define CTLR_PAGE_PG    (1u << 16)
#define CTLR_PAGE_ER    (1u << 17)
#define CTLR_PG_STRT    (1u << 21)
#define CTLR_EHMOD      (1u << 24)
#define STATR_BSY       (1u << 0)
#define STATR_WR_BSY    (1u << 1)
#define STATR_WRPRTERR  (1u << 4)
#define STATR_EOP       (1u << 5)

#define APP_WORD        (*(volatile uint32_t *)CATBOOT_APP_START)

/* ------------------------------------------------------------------ */
/* Time: SysTick counts HCLK (8MHz before the PLL, 48MHz after)        */
/* ------------------------------------------------------------------ */
static uint32_t ticks_per_ms = 8000u;

static void delay_ms(uint32_t ms)
{
    uint32_t t0 = STK_CNTL;
    while ((uint32_t)(STK_CNTL - t0) < ms * ticks_per_ms)
        ;
}

static void system_reset(void)
{
    PFIC_CFGR = PFIC_KEY_RESET;
    for (;;)
        ;
}

static bool app_present(void)
{
    uint32_t w = APP_WORD;
    return w != CATBOOT_ERASED_WORD && w != 0xFFFFFFFFu;
}

/* ------------------------------------------------------------------ */
/* Flash (fast page erase / program, as the SDK's *_Fast functions)    */
/* ------------------------------------------------------------------ */
static bool flash_wait(uint32_t mask)
{
    for (uint32_t n = 0; n < 2000000u; n++) { /* > 100ms at 48MHz */
        if (!(FLASH_STATR & mask))
            return !(FLASH_STATR & STATR_WRPRTERR);
    }
    return false;
}

static void flash_unlock(void)
{
    FLASH_KEYR     = FLASH_KEY1;
    FLASH_KEYR     = FLASH_KEY2;
    FLASH_MODEKEYR = FLASH_KEY1;
    FLASH_MODEKEYR = FLASH_KEY2;
    FLASH_STATR    = STATR_WRPRTERR | STATR_EOP; /* write 1 to clear */
    FLASH_CTLR &= ~CTLR_EHMOD;
}

static void flash_lock(void)
{
    FLASH_CTLR &= ~(CTLR_PAGE_ER | CTLR_PAGE_PG);
    FLASH_CTLR |= CTLR_FLOCK | CTLR_LOCK;
}

/* addr: 256-byte aligned, inside the application area (checked by the caller) */
static bool erase_page(uint32_t addr)
{
    FLASH_CTLR |= CTLR_PAGE_ER;
    FLASH_ADDR = addr;
    FLASH_CTLR |= CTLR_STRT;
    bool ok = flash_wait(STATR_BSY);
    FLASH_CTLR &= ~CTLR_PAGE_ER;
    return ok;
}

static bool program_page(uint32_t addr, const uint32_t *src)
{
    FLASH_CTLR |= CTLR_PAGE_PG;
    bool ok = flash_wait(STATR_BSY | STATR_WR_BSY);
    for (unsigned i = 0; ok && i < CATBOOT_PAGE_SIZE / 4u; i++) {
        ((volatile uint32_t *)addr)[i] = src[i];
        ok = flash_wait(STATR_WR_BSY);
    }
    if (ok) {
        FLASH_CTLR |= CTLR_PG_STRT;
        ok = flash_wait(STATR_BSY);
    }
    FLASH_CTLR &= ~CTLR_PAGE_PG;
    return ok;
}

/* ------------------------------------------------------------------ */
/* Protocol                                                            */
/* ------------------------------------------------------------------ */
static catboot_req_t  req;
static catboot_resp_t resp;
static uint32_t       wbuf[CATBOOT_WRITE_MAX / 4];
static uint8_t        boot_reason;

/* Constant part of the INFO answer */
static const catboot_info_t info_tpl = {
    .magic     = CATBOOT_INFO_MAGIC,
    .proto     = CATBOOT_PROTO_VERSION,
    .version   = CATBOOT_VERSION,
    .boot_size = CATBOOT_SIZE,
    .app_start = CATBOOT_APP_START,
    .flash_end = CATBOOT_FLASH_END,
    .page_size = CATBOOT_PAGE_SIZE,
    .write_max = CATBOOT_WRITE_MAX,
};

static void poll(void)
{
    usb_poll();
#if BOOT_LED
    /* PA3 (backlight) on for 2^22 ticks (87ms) out of every 2^26 (1.4s) at 48MHz */
    GPIO_BSHR(GPIOA_BASE) = (STK_CNTL >> 22) & 15u ? (1u << (3 + 16)) : (1u << 3);
#endif
}

/* Read one EP1 OUT packet. -1: the host restarted (usb_epoch changed) */
static int read_packet(void *dst, uint8_t epoch)
{
    for (;;) {
        poll();
        if (usb_epoch != epoch)
            return -1;
        int n = usb_rx(dst);
        if (n >= 0)
            return n;
    }
}

static void send_resp(void)
{
    resp.cmd = req.cmd;
    resp.seq = req.seq;
    uint8_t epoch = usb_epoch;
    while (usb_tx_busy()) {
        poll();
        if (usb_epoch != epoch)
            return; /* host restarted: nobody wants this answer */
    }
    usb_tx(&resp, sizeof(resp));
}

/* Normalizes the 0x0 alias and checks [addr, addr + len) against [lo, CATBOOT_FLASH_END) */
static uint8_t check_range(uint32_t lo)
{
    uint32_t a = req.addr;
    if (a < CATBOOT_ALIAS_END)
        a += CATBOOT_FLASH_BASE;
    req.addr = a;
    if (a < CATBOOT_FLASH_BASE || a >= CATBOOT_FLASH_END || req.len > CATBOOT_FLASH_END - a)
        return CATBOOT_ST_BAD_ADDR;
    if (a < lo)
        return CATBOOT_ST_PROTECTED;
    return CATBOOT_ST_OK;
}

/* Erase (src == 0) or erase + program + compare the pages of [req.addr, + req.len) */
static uint8_t flash_pages(const uint32_t *src)
{
    uint8_t st = CATBOOT_ST_OK;
    flash_unlock();
    for (uint32_t off = 0; off < req.len; off += CATBOOT_PAGE_SIZE) {
        uint32_t a = req.addr + off;
        poll(); /* a long ERASE must not starve EP0 */
        resp.value = a;
        if (!erase_page(a) || (src && !program_page(a, src + off / 4u))) {
            st = CATBOOT_ST_FLASH_ERR;
            break;
        }
        if (src) {
            for (unsigned i = 0; i < CATBOOT_PAGE_SIZE / 4u; i++) {
                if (((volatile uint32_t *)a)[i] != src[off / 4u + i]) {
                    resp.value = a + i * 4u;
                    st = CATBOOT_ST_VERIFY_ERR;
                    break;
                }
            }
            if (st)
                break;
        }
    }
    flash_lock();
    if (st == CATBOOT_ST_OK)
        resp.value = 0;
    return st;
}

static uint32_t crc32(const uint8_t *p, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void handle_request(void)
{
    uint8_t *d  = resp.data;
    uint8_t  st = CATBOOT_ST_OK;
    for (unsigned i = 0; i < sizeof(resp); i++)
        ((uint8_t *)&resp)[i] = 0;

    switch (req.cmd) {
    case CATBOOT_CMD_INFO: {
        catboot_info_t *in = (catboot_info_t *)d;
        for (unsigned i = 0; i < sizeof(info_tpl); i++)
            d[i] = ((const uint8_t *)&info_tpl)[i];
        in->reason    = boot_reason;
        in->flash_kb  = REG16(0x1FFFF7E0u);
        in->chip_id   = REG32(0x1FFFF704u);
        in->uid[0]    = REG32(0x1FFFF7E8u);
        in->uid[1]    = REG32(0x1FFFF7ECu);
        in->uid[2]    = REG32(0x1FFFF7F0u);
        break;
    }
    case CATBOOT_CMD_READ:
        st = check_range(CATBOOT_FLASH_BASE);
        if (!st && req.len > sizeof(resp.data))
            st = CATBOOT_ST_BAD_LEN;
        if (!st) {
            for (uint32_t i = 0; i < req.len; i++)
                d[i] = ((const volatile uint8_t *)req.addr)[i];
            resp.value = req.len;
        }
        break;

    case CATBOOT_CMD_CRC32:
        st = check_range(CATBOOT_FLASH_BASE);
        if (!st)
            resp.value = crc32((const uint8_t *)req.addr, req.len);
        break;

    case CATBOOT_CMD_ERASE:
    case CATBOOT_CMD_WRITE:
        st = check_range(CATBOOT_APP_START);
        if (!st && ((req.addr | req.len) & (CATBOOT_PAGE_SIZE - 1u)))
            st = CATBOOT_ST_BAD_ADDR;
        if (!st && (req.len == 0 || (req.cmd == CATBOOT_CMD_WRITE && req.len > CATBOOT_WRITE_MAX)))
            st = CATBOOT_ST_BAD_LEN;
        if (st)
            break;
        if (req.cmd == CATBOOT_CMD_ERASE) {
            st = flash_pages(0);
            break;
        }
        /* WRITE: first answer = "send the data" */
        send_resp();
        {
            uint8_t  epoch = usb_epoch;
            uint32_t got   = 0;
            while (got < req.len) {
                int n = read_packet((uint8_t *)wbuf + got, epoch);
                if (n < 0)
                    return; /* host restarted: drop the write, send nothing */
                got += (uint32_t)n;
                if (n != CATBOOT_PACKET)
                    break;   /* short packet: transfer ended early */
            }
            st = got == req.len ? flash_pages(wbuf) : CATBOOT_ST_BAD_LEN;
        }
        break;

    case CATBOOT_CMD_RESET:
        if (req.len > 1u) {
            st = CATBOOT_ST_BAD_LEN;
        } else if (req.len == 0 && !app_present()) {
            st = CATBOOT_ST_NO_APP;
        } else {
            resp.status = CATBOOT_ST_OK;
            send_resp();
            uint32_t t0 = STK_CNTL; /* let the host take the answer (up to 200ms) */
            while (usb_tx_busy() && (uint32_t)(STK_CNTL - t0) < 200u * 48000u)
                poll();
            /* Stay on the bus a little longer: Windows fails a transfer that has just
             * completed when it sees the disconnect before handing the data over. */
            for (t0 = STK_CNTL; (uint32_t)(STK_CNTL - t0) < 20u * 48000u;)
                poll();
            if (req.len == 1)
                BKP_DATAR10 = CATBOOT_MAGIC_BOOT;
            usb_detach();
            delay_ms(10);
            system_reset();
        }
        break;

    default:
        st = CATBOOT_ST_BAD_CMD;
        break;
    }
    resp.status = st;
    send_resp();
}

/* ------------------------------------------------------------------ */
/* Bootloader mode                                                     */
/* ------------------------------------------------------------------ */
static void __attribute__((noreturn)) bootloader(void)
{
    /* SYSCLK = HSI 8MHz (undivided) x 6 = 48MHz = HCLK = PCLK1 = PCLK2, USBCLK = PLL / 1 */
    EXTEN_CTR |= EXTEN_HSIPRE;
    RCC_CFGR0 = 0x00100000u; /* PLLMUL x6, PLLSRC HSI, USBPRE /1, prescalers /1 */
    RCC_CTLR |= RCC_PLLON;
    while (!(RCC_CTLR & RCC_PLLRDY))
        ;
    RCC_CFGR0 |= RCC_SW_PLL;
    while ((RCC_CFGR0 & RCC_SWS_MASK) != RCC_SWS_PLL)
        ;
    ticks_per_ms = 48000u;

#if BOOT_LED
    /* PA3: push-pull output, 2MHz */
    GPIO_CFGLR(GPIOA_BASE) = (GPIO_CFGLR(GPIOA_BASE) & ~(0xFu << 12)) | (0x2u << 12);
#endif

    delay_ms(20); /* D+ released long enough for the host to notice a detach */
    usb_init();

    for (;;) {
        poll();
        if (usb_rx((uint8_t *)&req) == (int)sizeof(req))
            handle_request();
    }
}

int main(void)
{
    uint32_t rst = RCC_RSTSCKR;
    RCC_RSTSCKR  = rst | RSTSCKR_RMVF; /* the next reset reports only its own cause */

    uint32_t apb1  = RCC_APB1PCENR;
    uint32_t apb2  = RCC_APB2PCENR;
    RCC_APB1PCENR  = apb1 | RCC_PWREN | RCC_BKPEN;
    RCC_APB2PCENR  = apb2 | RCC_IOPAEN;
    uint32_t cfglr = GPIO_CFGLR(GPIOA_BASE);
    uint32_t outdr = GPIO_OUTDR(GPIOA_BASE);
    GPIO_OUTDR(GPIOA_BASE) = outdr | 1u;                    /* PA0: pull-up ...  */
    GPIO_CFGLR(GPIOA_BASE) = (cfglr & ~0xFu) | 0x8u;        /* ... input         */
    PWR_CTLR |= PWR_DBP;
    STK_CTLR = STK_CTLR_STE | STK_CTLR_STCLK;               /* count HCLK        */

    uint16_t mark = (uint16_t)BKP_DATAR10;
    delay_ms(1); /* pull-up settles */

    uint8_t reason = 0;
    if (mark == CATBOOT_MAGIC_BOOT)
        reason = CATBOOT_REASON_MARK;
    else if (!(GPIO_INDR(GPIOA_BASE) & 1u))
        reason = CATBOOT_REASON_PA0;
    else if (!app_present())
        reason = CATBOOT_REASON_NO_APP;
#if BOOT_DOUBLE_RESET
    /* Only a plain NRST reset counts: never power-on / brown-out, so a battery running down
     * cannot trap the badge in the bootloader. A software or watchdog reset also drives NRST
     * and sets PINRSTF, so it must be the only flag. */
    else if ((rst & RSTSCKR_FLAGS) == RSTSCKR_PINRSTF) {
        if (mark == CATBOOT_MAGIC_ARMED) {
            reason = CATBOOT_REASON_DOUBLE;
        } else {
            BKP_DATAR10 = CATBOOT_MAGIC_ARMED;
            delay_ms(CATBOOT_DOUBLE_RESET_MS); /* a reset now enters the bootloader */
        }
    }
#endif
    BKP_DATAR10 = 0; /* consumed: the next plain reset starts the application */

    if (reason) {
        boot_reason = reason;
        bootloader();
    }

    /* Application: put back what was touched, then run its _start (CPU address 0x1000) */
    STK_CTLR = 0;
    GPIO_CFGLR(GPIOA_BASE) = cfglr;
    GPIO_OUTDR(GPIOA_BASE) = outdr;
    PWR_CTLR &= ~PWR_DBP;
    RCC_APB1PCENR = apb1;
    RCC_APB2PCENR = apb2;
    ((void (*)(void))(CATBOOT_APP_START - CATBOOT_FLASH_BASE))();
    for (;;)
        ;
}
