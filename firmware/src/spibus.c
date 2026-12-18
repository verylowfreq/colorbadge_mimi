/*
 * spibus.c - SPI1 shared by the LCD (CS = PB0) and the external flash (CS = PB1).
 *
 * SCK/MOSI/MISO stay on PA5/PA7/PA6 (no remap). Switching devices only has to make sure
 * the previous transfer has finished and the LCD's CS is released before the clock speed
 * changes (SPE toggles while no device is selected, so a stray edge is harmless).
 * The flash driver raises its CS at the end of every command, so it is always high here.
 */
#include <stdbool.h>
#include "spibus.h"
#include "config.h"

/* GPIO CFGLR/CFGHR 4-bit field values: CNF[1:0] MODE[1:0] */
#define CFG_OUT_PP   0x3u /* push-pull output, 50MHz      */
#define CFG_AF_PP    0xBu /* alternate push-pull, 50MHz   */
#define CFG_IN_PULL  0x8u /* input with pull-up/-down (ODR selects) */

#define PIN_N(pin_mask) ((unsigned)__builtin_ctz(pin_mask))

#define DMA_TX_CH       DMA1_Channel3
#define DMA_RX_CH       DMA1_Channel2
#define DMA_TX_TC       DMA1_FLAG_TC3
#define DMA_TX_ALL      DMA1_FLAG_GL3
#define DMA_RX_TC       DMA1_FLAG_TC2
#define DMA_RX_ALL      DMA1_FLAG_GL2
#define DMA_MAX         0xFFFFu

#define DMA_TX_CFG (DMA_DIR_PeripheralDST | DMA_Mode_Normal | DMA_PeripheralInc_Disable | \
                    DMA_PeripheralDataSize_Byte | DMA_MemoryDataSize_Byte |             \
                    DMA_Priority_High | DMA_M2M_Disable)
#define DMA_RX_CFG (DMA_DIR_PeripheralSRC | DMA_Mode_Normal | DMA_PeripheralInc_Disable | \
                    DMA_MemoryInc_Enable | DMA_PeripheralDataSize_Byte |                \
                    DMA_MemoryDataSize_Byte | DMA_Priority_VeryHigh | DMA_M2M_Disable)

static spibus_dev_t cur = SPIBUS_NONE;

static void pin_cfg(GPIO_TypeDef *g, uint16_t pin_mask, uint32_t cfg)
{
    unsigned          n  = PIN_N(pin_mask);
    volatile uint32_t *r = (n < 8) ? &g->CFGLR : &g->CFGHR;
    unsigned          sh = (n & 7u) * 4u;
    *r = (*r & ~(0xFu << sh)) | (cfg << sh);
}

/* High-speed receive mode (SPI1->HSCR), needed only when the flash is read at PCLK/2
 * (as in the SDK SPI_LCD sample). The LCD side always runs with HSCR = 0. */
#define FLASH_HSRX (FLASH_SPI_PRESCALER == SPI_BaudRatePrescaler_2)
/* Whether switching devices has to touch BR/HSCR at all */
#define SPEED_SWITCH (FLASH_SPI_PRESCALER != LCD_SPI_PRESCALER || FLASH_HSRX)

static void set_speed(uint16_t prescaler, int hsrx)
{
    SPI1->CTLR1 &= (uint16_t)~SPI_CTLR1_SPE;
    SPI1->CTLR1 = (uint16_t)((SPI1->CTLR1 & ~SPI_CTLR1_BR) | prescaler);
    SPI1->HSCR  = hsrx ? 1u : 0u;
    SPI1->CTLR1 |= SPI_CTLR1_SPE;
}

#if LCD_USE_DMA || FLASH_USE_DMA
static volatile bool tx_dma_busy; /* a TX DMA was started and not yet waited for */
#endif

void spibus_wait_idle(void)
{
#if LCD_USE_DMA || FLASH_USE_DMA
    spibus_dma_tx_wait(); /* an asynchronous transfer may still be running */
#endif
    while (!(SPI1->STATR & SPI_I2S_FLAG_TXE))
        ;
    while (SPI1->STATR & SPI_I2S_FLAG_BSY)
        ;
}

void spibus_rx_flush(void)
{
    /* Reading DATAR then STATR clears RXNE and OVR */
    (void)SPI1->DATAR;
    (void)SPI1->STATR;
}

void spibus_init(void)
{
    SPI_InitTypeDef spi = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB | RCC_APB2Periph_SPI1,
                           ENABLE);

    /* Both chip selects high first (PB0/PB1 float after reset) */
    LCD_CS_GPIO->BSHR = LCD_CS_PIN;
    pin_cfg(LCD_CS_GPIO, LCD_CS_PIN, CFG_OUT_PP);
    FLASH_CS_GPIO->BSHR = FLASH_CS_PIN;
    pin_cfg(FLASH_CS_GPIO, FLASH_CS_PIN, CFG_OUT_PP);

    /* Mode 3 (CPOL=1, CPHA=1): supported by both the ST7789 and the AT25SF321B. */
    spi.SPI_Direction         = SPI_Direction_2Lines_FullDuplex;
    spi.SPI_Mode              = SPI_Mode_Master;
    spi.SPI_DataSize          = SPI_DataSize_8b;
    spi.SPI_CPOL              = SPI_CPOL_High;
    spi.SPI_CPHA              = SPI_CPHA_2Edge;
    spi.SPI_NSS               = SPI_NSS_Soft;
    spi.SPI_BaudRatePrescaler = LCD_SPI_PRESCALER;
    spi.SPI_FirstBit          = SPI_FirstBit_MSB;
    spi.SPI_CRCPolynomial     = 7;
    SPI_Init(SPI1, &spi);
    SPI1->HSCR = 0;
    SPI_Cmd(SPI1, ENABLE);

    /* SCK/MOSI to SPI1 (SCK idles high from here on), MISO pulled up while nobody drives it */
    SPI_GPIO->BSHR = SPI_MISO_PIN;
    pin_cfg(SPI_GPIO, SPI_SCK_PIN, CFG_AF_PP);
    pin_cfg(SPI_GPIO, SPI_MOSI_PIN, CFG_AF_PP);
    pin_cfg(SPI_GPIO, SPI_MISO_PIN, CFG_IN_PULL);
    cur = SPIBUS_LCD;

#if LCD_USE_DMA || FLASH_USE_DMA
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_DMA1, ENABLE);
    DMA_TX_CH->CFGR  = 0;
    DMA_RX_CH->CFGR  = 0;
    DMA_TX_CH->PADDR = (uint32_t)&SPI1->DATAR;
    DMA_RX_CH->PADDR = (uint32_t)&SPI1->DATAR;
    DMA1->INTFCR     = DMA_TX_ALL | DMA_RX_ALL;
    SPI_I2S_DMACmd(SPI1, SPI_I2S_DMAReq_Tx, ENABLE);
#endif
}

spibus_dev_t spibus_current(void)
{
    return cur;
}

void spibus_select(spibus_dev_t dev)
{
    if (dev == cur)
        return;
    spibus_wait_idle();

    /* Release the LCD. If it was in the middle of RAMWR, st7789.c resumes with RAMWRC. */
    LCD_CS_GPIO->BSHR = LCD_CS_PIN;

    if (SPEED_SWITCH) {
        if (dev == SPIBUS_FLASH)
            set_speed(FLASH_SPI_PRESCALER, FLASH_HSRX);
        else
            set_speed(LCD_SPI_PRESCALER, 0);
    }
    if (dev == SPIBUS_FLASH)
        spibus_rx_flush();
    cur = dev;
}

void spibus_write(uint8_t b)
{
    while (!(SPI1->STATR & SPI_I2S_FLAG_TXE))
        ;
    SPI1->DATAR = b;
}

uint8_t spibus_xfer(uint8_t b)
{
    while (!(SPI1->STATR & SPI_I2S_FLAG_TXE))
        ;
    SPI1->DATAR = b;
    while (!(SPI1->STATR & SPI_I2S_FLAG_RXNE))
        ;
    return (uint8_t)SPI1->DATAR;
}

#if LCD_USE_DMA || FLASH_USE_DMA
void spibus_dma_tx_start(const void *src, uint32_t n, int minc)
{
    spibus_dma_tx_wait(); /* one transfer at a time */
    DMA_TX_CH->CFGR  = 0; /* channel must be disabled to reload */
    DMA1->INTFCR     = DMA_TX_ALL;
    DMA_TX_CH->MADDR = (uint32_t)src;
    DMA_TX_CH->CNTR  = n;
    DMA_TX_CH->CFGR  = DMA_TX_CFG | (minc ? DMA_MemoryInc_Enable : DMA_MemoryInc_Disable) |
                      DMA_CFGR1_EN;
    tx_dma_busy = true;
}

void spibus_dma_tx_wait(void)
{
    if (!tx_dma_busy)
        return;
    while (!(DMA1->INTFR & DMA_TX_TC))
        ;
    DMA_TX_CH->CFGR = 0;
    DMA1->INTFCR    = DMA_TX_ALL;
    tx_dma_busy     = false;
}

void spibus_dma_tx(const void *src, uint32_t n, int minc)
{
    const uint8_t *p = src;
    while (n) {
        uint32_t c = n > DMA_MAX ? DMA_MAX : n;
        spibus_dma_tx_start(p, c, minc);
        spibus_dma_tx_wait();
        if (minc)
            p += c;
        n -= c;
    }
}

void spibus_dma_rx(void *dst, uint32_t n)
{
    static uint8_t dummy = 0xFF; /* non-const: must be in SRAM for DMA */
    uint8_t *p = dst;

    spibus_wait_idle();
    spibus_rx_flush();
    SPI_I2S_DMACmd(SPI1, SPI_I2S_DMAReq_Rx, ENABLE);
    while (n) {
        uint32_t c = n > DMA_MAX ? DMA_MAX : n;
        DMA_RX_CH->CFGR  = 0;
        DMA1->INTFCR     = DMA_RX_ALL;
        DMA_RX_CH->MADDR = (uint32_t)p;
        DMA_RX_CH->CNTR  = c;
        DMA_RX_CH->CFGR  = DMA_RX_CFG | DMA_CFGR1_EN;  /* RX armed before TX starts */
        spibus_dma_tx_start(&dummy, c, 0);
        while (!(DMA1->INTFR & DMA_RX_TC))
            ;
        DMA_RX_CH->CFGR = 0;
        DMA1->INTFCR    = DMA_RX_ALL;
        spibus_dma_tx_wait();
        p += c;
        n -= c;
    }
    SPI_I2S_DMACmd(SPI1, SPI_I2S_DMAReq_Rx, DISABLE);
}
#endif
