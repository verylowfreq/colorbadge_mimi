/*
 * bootreq.c - restart into the CAT Bootloader (see bootreq.h).
 *
 * The bootloader checks BKP_DATAR10 at every reset: CATBOOT_MAGIC_BOOT makes it stay (and
 * clears the mark, so the reset after the update starts the application again). The backup
 * domain keeps its value over a system reset.
 */
#include "bootreq.h"
#include "ch32v20x.h"
#include "timebase.h"
#include "usb/usbapp.h"
#include "../boot/catboot_proto.h"

_Static_assert(BKP_BASE + 0x28u == CATBOOT_BKP_DATAR10, "BKP_DATAR10 address");

void bootreq_enter(void)
{
    delay_ms(20);    /* the request's status stage completes first (host sees success) */
    usbapp_detach(); /* the host notices the unplug before the bootloader enumerates */

    RCC->APB1PCENR |= RCC_PWREN | RCC_BKPEN;
    PWR->CTLR |= PWR_CTLR_DBP;
    BKP->DATAR10 = CATBOOT_MAGIC_BOOT;

    delay_ms(10);
    NVIC_SystemReset();
    for (;;)
        ;
}
