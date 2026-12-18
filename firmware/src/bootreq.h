/*
 * bootreq.h - restart into the CAT Bootloader (boot/, protocol in boot/catboot_proto.h).
 * Requested over USB with SLD_VREQ_BOOTLOADER (src/usb/proto.h); run from the main loop.
 */
#ifndef BOOTREQ_H
#define BOOTREQ_H

/* Detaches from USB, leaves the "stay in the bootloader" mark in BKP_DATAR10 and resets.
 * Does not return. */
void bootreq_enter(void) __attribute__((noreturn));

#endif
