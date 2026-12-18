/*
 * extflash.c - AT25SF321B driver (Read Array 03h, Page Program 02h, Erase 20h/52h/D8h)
 *
 * Timing from the AT25SF321B datasheet (Rev. I), typ/max: tPP 0.4/3.4ms,
 * erase 4KB 55/250ms, 32KB 120/450ms, 64KB 200/700ms, tWRSR 5/30ms.
 * Timeouts below are a few times the max values.
 *
 * Protection: SR1 holds SRP0 and BP4..BP0, SR2 holds CMP (and QE, SRP1, LB1..3). With CMP = 1
 * the BP bits select the *unprotected* part, so BP = 0 and CMP = 1 protects everything.
 * The array is writable only with BP = 0 and CMP = 0 (factory default).
 */
#include "extflash.h"
#include "spibus.h"
#include "timebase.h"
#include "config.h"

#define CMD_WRSR   0x01
#define CMD_PP     0x02
#define CMD_READ   0x03
#define CMD_RDSR   0x05
#define CMD_RDSR2  0x35
#define CMD_WRSR2  0x31
#define CMD_WREN   0x06
#define CMD_SE     0x20
#define CMD_BE32   0x52
#define CMD_JEDEC  0x9F
#define CMD_RDP    0xAB /* release from deep power-down */
#define CMD_BE64   0xD8
#define CMD_DP     0xB9 /* deep power-down */

/* tEDPD (CS high -> deep power-down) and tRDPD (CS high -> standby after ABh): 20us max on
 * the AT25SF321B, 3..20us on the alternatives in HARDWARE_V2.md */
#define T_DPD_US   30u

#define SR_WIP     0x01u
#define SR_WEL     0x02u
#define SR_BP_MASK 0x7Cu /* BP0..BP4 (SR1)           */
#define SR2_CMP    0x40u /* complement protect (SR2) */
#define SR2_WMASK  0x7Bu /* R/W bits of SR2: CMP LB3 LB2 LB1 QE SRP1 */

#define CS_LOW()  (FLASH_CS_GPIO->BCR = FLASH_CS_PIN)
#define CS_HIGH() (FLASH_CS_GPIO->BSHR = FLASH_CS_PIN)

static bool     ready;     /* extflash_init succeeded */
static bool     asleep;    /* in deep power-down */
static uint32_t dp_ticks;  /* tb_ticks() when it went to sleep */

/* Out of deep power-down before any other command (the chip ignores everything but ABh) */
static void wake(void)
{
    if (!asleep)
        return;
    while (tb_elapsed_us(dp_ticks) < T_DPD_US) /* tEDPD: must be fully asleep first */
        ;
    spibus_select(SPIBUS_FLASH);
    spibus_rx_flush();
    CS_LOW();
    (void)spibus_xfer(CMD_RDP);
    spibus_wait_idle();
    CS_HIGH();
    delay_us(T_DPD_US); /* tRDPD */
    asleep = false;
}

static void begin(uint8_t cmd)
{
    wake();
    spibus_select(SPIBUS_FLASH);
    spibus_rx_flush();
    CS_LOW();
    (void)spibus_xfer(cmd);
}

static void end(void)
{
    spibus_wait_idle();
    CS_HIGH();
}

static void send_addr(uint32_t addr)
{
    (void)spibus_xfer((uint8_t)(addr >> 16));
    (void)spibus_xfer((uint8_t)(addr >> 8));
    (void)spibus_xfer((uint8_t)addr);
}

static uint8_t read_reg(uint8_t cmd)
{
    begin(cmd);
    uint8_t sr = spibus_xfer(0xFF);
    end();
    return sr;
}

static uint8_t read_sr(void)
{
    return read_reg(CMD_RDSR);
}

static void simple_cmd(uint8_t cmd)
{
    begin(cmd);
    end();
}

static bool wait_ready(uint32_t timeout_ms)
{
    uint32_t t0 = millis();
    while (read_sr() & SR_WIP) {
        if ((uint32_t)(millis() - t0) > timeout_ms)
            return false;
    }
    return true;
}

static bool write_enable(void)
{
    simple_cmd(CMD_WREN);
    return (read_sr() & SR_WEL) != 0;
}

uint32_t extflash_read_jedec(void)
{
    begin(CMD_JEDEC);
    uint32_t id = (uint32_t)spibus_xfer(0xFF) << 16;
    id |= (uint32_t)spibus_xfer(0xFF) << 8;
    id |= spibus_xfer(0xFF);
    end();
    return id;
}

/* Write one status register (01h = SR1, 31h = SR2; one data byte each). */
static void write_reg(uint8_t cmd, uint8_t val)
{
    if (!write_enable())
        return;
    begin(cmd);
    (void)spibus_xfer(val);
    end();
    wait_ready(100); /* tWRSR max 30ms */
}

bool extflash_init(uint32_t *jedec_out)
{
    asleep = false;
    simple_cmd(CMD_RDP); /* wakes it after a reset without power cycle; harmless otherwise */
    delay_us(50);        /* tRDPD (CS high to standby), a few us */

    uint32_t id = extflash_read_jedec();
    if (jedec_out)
        *jedec_out = id;
    if (id != FLASH_JEDEC_ID)
        return false;

    /* Factory default is unprotected; clear BP/CMP if someone set them.
     * SRP0 is cleared too, QE/SRP1/LB are kept as they are. */
    uint8_t sr1 = read_sr();
    if (sr1 & SR_BP_MASK)
        write_reg(CMD_WRSR, 0x00);
    uint8_t sr2 = read_reg(CMD_RDSR2);
    if (sr2 & SR2_CMP)
        write_reg(CMD_WRSR2, (uint8_t)(sr2 & SR2_WMASK & ~SR2_CMP));

    ready = (read_sr() & SR_BP_MASK) == 0 && (read_reg(CMD_RDSR2) & SR2_CMP) == 0;
    return ready;
}

void extflash_sleep(void)
{
    if (!ready || asleep)
        return;
    simple_cmd(CMD_DP);
    asleep   = true;
    dp_ticks = tb_ticks();
}

void extflash_read(uint32_t addr, void *dst, uint32_t len)
{
    begin(CMD_READ);
    send_addr(addr);
#if FLASH_USE_DMA
    spibus_dma_rx(dst, len);
#else
    uint8_t *p = dst;
    while (len--)
        *p++ = spibus_xfer(0xFF);
#endif
    end();
}

bool extflash_program_page(uint32_t addr, const void *src, uint32_t len)
{
    const uint8_t *p = src;
    if (len == 0 || (addr % EXTFLASH_PAGE) + len > EXTFLASH_PAGE)
        return false;
    if (!write_enable())
        return false;
    begin(CMD_PP);
    send_addr(addr);
    while (len--)
        (void)spibus_xfer(*p++);
    end();
    return wait_ready(20); /* tPP max 3.4ms */
}

static bool erase(uint8_t cmd, uint32_t addr, uint32_t timeout_ms)
{
    if (!write_enable())
        return false;
    begin(cmd);
    send_addr(addr);
    end();
    return wait_ready(timeout_ms);
}

bool extflash_erase_sector(uint32_t addr)
{
    return erase(CMD_SE, addr, 1000);   /* max 250ms */
}

bool extflash_erase_block32(uint32_t addr)
{
    return erase(CMD_BE32, addr, 2000); /* max 450ms */
}

bool extflash_erase_block64(uint32_t addr)
{
    return erase(CMD_BE64, addr, 3000); /* max 700ms */
}
