/* usb.h - CAT Bootloader 2: polled USBD (FSDEV) device, vendor interface with Bulk EP1 OUT/IN */
#ifndef CATBOOT_USB_H
#define CATBOOT_USB_H

#include <stdint.h>
#include <stdbool.h>

void usb_init(void);   /* USBCLK must be 48MHz. Pulls D+ up: the host enumerates from here */
void usb_poll(void);   /* call often: handles bus reset, EP0 and the EP1 events            */
void usb_detach(void); /* D+ pull-up off (before a reset)                                  */

/* Incremented on bus reset, SET_CONFIGURATION and CLEAR_FEATURE(HALT) of EP1: a change
 * means the host restarted, so a half-done transfer must be dropped. */
extern volatile uint8_t usb_epoch;

/* EP1 OUT: copy the received packet (<= 64 bytes) to dst and re-arm. -1 = nothing yet. */
int  usb_rx(uint8_t *dst);
/* EP1 IN: true while the last packet has not been taken by the host */
bool usb_tx_busy(void);
void usb_tx(const void *src, uint16_t len);

#endif
