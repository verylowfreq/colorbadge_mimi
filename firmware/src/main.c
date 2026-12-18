/*
 * main.c - CH32V203K8T6 + SPI LCD + AT25SF321B: USB-writable image slideshow
 *           (hardware V2, see HARDWARE_V2.md). LCD: ST7789 240x240 / 320x240 or ILI9341
 *           320x240 (LCD_CONTROLLER in config.h).
 *
 *  - Still images and videos (BC1 or raw RGB565 BE, LCD_W x LCD_H) live in the 128 slots of
 *    the external SPI flash (src/usb/proto.h). They are written from the PC over USB
 *    (vendor class + WinUSB, host/slides.py or web/index.html).
 *  - Standalone, they are shown as a slideshow. Without any item the built-in image in the
 *    internal non-zero-wait flash is shown (see app.c).
 *  - Switches: SW1 brightness (held: settings menu, menu.c), SW2 / SW3 previous / next item,
 *    SW2 + SW3 pause / resume the slideshow. Their state is always readable over USB
 *    (GET_INPUT); during the live display (frames streamed from the PC, app.c) they do
 *    nothing on the device.
 *
 * Clocks: SYSCLK 96MHz (HSI PLL). Reading the internal non-zero-wait area above 120MHz
 * would require dividing HCLK; at 96MHz the flash clock (SYSCLK/2 = 48MHz) is within limits.
 * USBCLK = PLL / 2 = 48MHz.
 *
 * printf: PA9 (UART1 TX on V1) is LCD DC on V2, so debug.c is built with DEBUG=0 and printf
 * output goes nowhere. USART_Printf_Init() must not be called (it would claim PA9).
 */
#include "debug.h"
#include "config.h"
#include "timebase.h"
#include "clockguard.h"
#include "spibus.h"
#include "st7789.h"
#include "extflash.h"
#include "buttons.h"
#include "backlight.h"
#include "power.h"
#include "app.h"
#include "menu.h"
#include "battery.h"
#include "usb/usbapp.h"

#define FILL_HOLD_MS 500u /* how long each startup fill color is shown */

static void color_check(void)
{
    static const uint16_t colors[] = {
        RGB565_BLACK, RGB565_RED, RGB565_GREEN, RGB565_BLUE, RGB565_WHITE,
    };
    static const char *const names[] = { "black", "red", "green", "blue", "white" };

    for (unsigned i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
        uint32_t t0 = tb_ticks();
        st7789_fill(colors[i]);
        printf("fill %s: %u us\r\n", names[i], (unsigned)tb_elapsed_us(t0));
        delay_ms(FILL_HOLD_MS);
    }
}

int main(void)
{
    /* INTSYSCR = 0: hardware prologue/epilogue (HPE) and nesting off. The SDK startup enables
     * them, but with upstream GCC the handlers use the standard interrupt attribute, which
     * saves registers itself (see usb_stack tutorial, chapter 01). Done before any IRQ. */
    __asm volatile("csrw 0x804, zero");

    SystemCoreClockUpdate();
    timebase_init(SystemCoreClock); /* replaces Delay_Init/Delay_Ms (they stop SysTick) */
    RCC_USBCLKConfig(RCC_USBCLKSource_PLLCLK_Div2); /* 96MHz / 2 = 48MHz */
    clockguard_init();

    printf("\r\nSystemClk:%u\r\n", (unsigned)SystemCoreClock);
    printf("LCD transfer: %s\r\n", st7789_xfer_mode());

    power_init();     /* unused pins, probes, idle wake-up tick */
    battery_init();   /* PA4 analog (battery voltage) */
    buttons_init();
    backlight_init(); /* PWM running, backlight off until the panel is initialized */
    spibus_init();
    st7789_init();
    backlight_set(BL_START_LEVEL); /* SW1 steps through the levels */
    color_check();

    uint32_t jedec    = 0;
    bool     flash_ok = extflash_init(&jedec);
    printf("ext flash: JEDEC %06lx %s\r\n", (unsigned long)jedec,
           flash_ok ? FLASH_NAME " OK" : "NOT FOUND (slideshow disabled)");

    app_init(flash_ok, jedec);
    usbapp_init(); /* USB pull-up on: the PC enumerates from here */

    bool mute = false; /* switches for the PC only: live display, then until all released */
    for (;;) {
        uint32_t idle    = app_poll();
        uint8_t  pressed = buttons_poll();
        usbapp_set_buttons(buttons_held(), pressed);
        /* SW1: short = brightness (on release), held MENU_HOLD_MS = settings menu */
        uint8_t  sw1     = buttons_hold(BTN_SW1, MENU_HOLD_MS);
        /* SW2 / SW3 act on release, so that pressing both differs from either alone */
        uint8_t  nav     = buttons_chord(BTN_SW2 | BTN_SW3);

        if (app_live())
            mute = true;
        if (mute) {
            /* The events are dropped: a press made during the live display does nothing
             * on the device, also when it ends after the live display */
            if (!app_live() && !buttons_held())
                mute = false;
        } else if (menu_active()) {
            /* the menu takes SW2 / SW3 as they go down; their release does nothing */
            if (sw1 || (pressed & (BTN_SW2 | BTN_SW3))) {
                menu_input(sw1, pressed);
                idle = 0;
            }
        } else if (sw1 == BTN_EV_LONG) {
            app_open_menu();
            idle = 0;
        } else if (sw1 == BTN_EV_SHORT) {
            backlight_next();
            printf("backlight level %u\r\n", backlight_level());
            idle = 0;
        } else if (nav) {
            if (nav == (BTN_SW2 | BTN_SW3))
                app_toggle_pause();
            else
                app_step(nav == BTN_SW2 ? -1 : 1);
            idle = 0;
        }
        if (clockguard_poll())
            printf("clock config repaired (%u)\r\n", (unsigned)clockguard_repairs());
        power_idle(idle); /* sleep until the next tick / interrupt when nothing is due */
    }
}
