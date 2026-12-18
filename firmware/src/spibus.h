/*
 * spibus.h - SPI1 (PA5/PA6/PA7) shared by the ST7789 (CS = PB0) and the external flash
 *            (CS = PB1).
 *
 * Both devices sit on the same SCK/MOSI/MISO lines; the chip selects decide who listens.
 * spibus_select() switches the bus between them: it waits for any transfer to finish,
 * releases the LCD's CS when leaving the LCD, and changes the SPI clock if the two devices
 * use different speeds. Asserting CS for a transfer is up to each driver (st7789.c,
 * extflash.c). Call spibus_select() before every access; it is a no-op when the device is
 * already selected. Main-loop context only (not from ISRs).
 */
#ifndef SPIBUS_H
#define SPIBUS_H

#include <stdint.h>

typedef enum {
    SPIBUS_NONE = 0,
    SPIBUS_LCD,
    SPIBUS_FLASH,
} spibus_dev_t;

void spibus_init(void);                 /* SPI1 mode 3, LCD selected, both CS high     */
void spibus_select(spibus_dev_t dev);
spibus_dev_t spibus_current(void);

void    spibus_wait_idle(void);          /* TX empty and not busy                      */
void    spibus_write(uint8_t b);         /* TX only, RX ignored (LCD)                  */
uint8_t spibus_xfer(uint8_t b);          /* full duplex (flash). Needs a clean RX.     */
void    spibus_rx_flush(void);           /* drop stale RX data / clear OVR             */

/* DMA (DMA1 Ch3 = SPI1_TX, Ch2 = SPI1_RX). Blocking unless noted.
 * spibus_dma_tx_start() returns while the transfer runs; spibus_dma_tx_wait() (a no-op when
 * nothing is pending) ends it. spibus_wait_idle(), spibus_select() and the next DMA start
 * wait for a pending transfer themselves, so the bus is never switched mid-transfer. */
void spibus_dma_tx_start(const void *src, uint32_t n, int minc); /* 1 <= n <= 65535, async */
void spibus_dma_tx_wait(void);
void spibus_dma_tx(const void *src, uint32_t n, int minc);       /* any n, split in 64K */
void spibus_dma_rx(void *dst, uint32_t n);                       /* sends 0xFF, any n   */

#endif
