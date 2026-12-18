/*
 * config.h - board / LCD configuration for CH32V203K8T6 + ST7789 (240x240 or 320x240, SPI)
 *            or ILI9341 (320x240, SPI); LCD_CONTROLLER below
 *
 * Hardware V2 wiring (LQFP32, see HARDWARE_V2.md):
 *   SPI1 SCK  -- PA5   shared by the LCD and the external flash (SPI mode 3)
 *   SPI1 MISO -- PA6   flash SO (the LCD does not drive it)
 *   SPI1 MOSI -- PA7   LCD SDA / flash SI
 *   LCD CS    -- PB0   (ILI9341 modules: leave the LCD's SDO/MISO pin unconnected)
 *   LCD RES   -- PA8
 *   LCD DC    -- PA9   (was UART1 TX: printf output is disabled, see build.ninja)
 *   LCD BLK   -- PA3   PWM (TIM2_CH4), brightness levels below
 *   Flash CS  -- PB1   AT25SF321B, WP# / HOLD# tied to 3.3V on the board (QE = 0)
 *   Push SW 1/2/3 -- PA0 / PA1 / PA2   (SW1: backlight brightness, held: settings menu)
 *   PA4       -- NiMH cell through 10k ohm (ADC1 channel 4, battery.c)
 *   PA10      -- VBUS / 2 (USB 5V through a 1:1 divider): high = powered from USB (battery.c)
 *   PD0 / PD1 -- measurement probes (OSC_IN/OSC_OUT as GPIO): CPU awake / drawing
 *   SWDIO/SWCLK  -- PA13/PA14 (left free for WCH-Link)
 *   USB D-/D+    -- PA11/PA12 (USBD)
 */
#ifndef CONFIG_H
#define CONFIG_H

#include "ch32v20x.h"

/* ---- LCD controller ----
 * LCD_ST7789  : ST7789 modules. 240x240 IPS (hardware V2, default size) or a 240x320
 *               ST7789V panel used in landscape (`-DLCD_W=320`).
 * LCD_ILI9341 : 240x320 ILI9341 module (with CS), used in landscape (320x240).
 * Override with e.g. `defines = -DLCD_CONTROLLER=LCD_ST7789` in build.ninja. */
#define LCD_ST7789       1
#define LCD_ILI9341      2
#ifndef LCD_CONTROLLER
#define LCD_CONTROLLER   LCD_ILI9341
#endif

/* ---- LCD geometry ----
 * LCD_W x LCD_H   : visible pixels after rotation (always landscape or square) = the size of
 *                   every picture (stored stills, video frames, built-in image). Reported to
 *                   the host (GET_INFO), which converts pictures to it.
 * LCD_X/Y_OFFSET  : where the visible area starts in the controller's frame memory
 * LCD_FB_H        : frame memory lines (vertical scroll), 320 on both controllers */
#define LCD_FB_H         320u

#if LCD_CONTROLLER == LCD_ST7789

#ifndef LCD_W
#define LCD_W            240u   /* 320 for a 240x320 ST7789V panel in landscape */
#endif
#ifndef LCD_H
#define LCD_H            240u
#endif
/* MADCTL (0x36): MY MX MV ML RGB MH - -   (RGB order) and the matching offsets into the
 * ST7789 240x320 frame memory. A 240x240 panel shows 240 of the 320 lines:
 *   0x00  normal                    offsets 0 / 0
 *   0x60  MX|MV: 90 deg clockwise   offsets 0 / 0      <- current
 *   0xC0  MY|MX: 180 deg            LCD_Y_OFFSET = 80
 *   0xA0  MY|MV: 90 deg counter-cw  LCD_X_OFFSET = 80
 * A 320x240 panel (landscape): 0x60 or 0xA0, offsets 0 / 0. */
#ifndef LCD_MADCTL
#define LCD_MADCTL       0x60u
#endif
#ifndef LCD_X_OFFSET
#define LCD_X_OFFSET     0u
#endif
#ifndef LCD_Y_OFFSET
#define LCD_Y_OFFSET     0u
#endif
/* Turned by 180 degrees from 0x60 (settings menu: flip): 0xA0. With MV the X axis runs
 * along the 320 frame-memory lines, so a 240-wide picture then starts at line 80. */
#ifndef LCD_MADCTL_FLIP
#define LCD_MADCTL_FLIP  0xA0u
#endif
#ifndef LCD_X_OFFSET_FLIP
#define LCD_X_OFFSET_FLIP (LCD_FB_H - LCD_W)
#endif
#ifndef LCD_Y_OFFSET_FLIP
#define LCD_Y_OFFSET_FLIP 0u
#endif
/* 1: send INVON (most ST7789 IPS modules need this for correct colors) */
#ifndef LCD_INVERT
#define LCD_INVERT       1
#endif
/* SPI1 sits on APB2 (= HCLK = 96MHz). /2 -> 48MHz, /4 -> 24MHz.
 * ST7789 write clock limit is ~62.5MHz (tSCYCW >= 16ns). */
#ifndef LCD_SPI_PRESCALER
#define LCD_SPI_PRESCALER SPI_BaudRatePrescaler_2
#endif

#elif LCD_CONTROLLER == LCD_ILI9341

#define LCD_W            320u
#define LCD_H            240u
/* Landscape. MADCTL (0x36): MY MX MV ML BGR MH - -. Most ILI9341 modules have a BGR panel
 * (bit 3 = 0x08):
 *   0x28  MV|BGR:       landscape 320x240                       <- current
 *   0xE8  MY|MX|MV|BGR: landscape, 180 deg from 0x28
 * Red and blue swapped on screen -> toggle 0x08. Mirrored -> toggle MX (0x40) or MY (0x80).
 * The frame memory is exactly 240x320, so the offsets are 0. */
#ifndef LCD_MADCTL
#define LCD_MADCTL       0x28u
#endif
#ifndef LCD_X_OFFSET
#define LCD_X_OFFSET     0u
#endif
#ifndef LCD_Y_OFFSET
#define LCD_Y_OFFSET     0u
#endif
/* Turned by 180 degrees (settings menu: flip). NOT TESTED on hardware yet (2026-12-04,
 * no ILI9341 board at hand): if the picture is mirrored, try 0x88 or 0x48. */
#ifndef LCD_MADCTL_FLIP
#define LCD_MADCTL_FLIP  0xE8u
#endif
#ifndef LCD_X_OFFSET_FLIP
#define LCD_X_OFFSET_FLIP 0u
#endif
#ifndef LCD_Y_OFFSET_FLIP
#define LCD_Y_OFFSET_FLIP 0u
#endif
/* TN ILI9341 panels need no inversion; set 1 if the colors come out negative (IPS). */
#ifndef LCD_INVERT
#define LCD_INVERT       0
#endif
/* The ILI9341 datasheet specifies only 10MHz for writes (tscycw >= 100ns), but modules
 * commonly run at 40MHz and more; the tested one shows correct pictures at 48MHz
 * (README 15.2). /2 = 48MHz by default; if the picture is garbled, fall back to /4 = 24MHz
 * with `defines = -DLCD_SPI_PRESCALER=SPI_BaudRatePrescaler_4`. */
#ifndef LCD_SPI_PRESCALER
#define LCD_SPI_PRESCALER SPI_BaudRatePrescaler_2
#endif

#else
#error "unknown LCD_CONTROLLER"
#endif

/* ---- Pixel transfer mode ----
 * LCD_USE_DMA 0 : CPU polling, 1 : DMA1 Channel3 (SPI1_TX). Commands are always polled. */
#ifndef LCD_USE_DMA
#define LCD_USE_DMA      1
#endif

/* Only with LCD_USE_DMA = 1:
 *   1 : DMA reads the bitmap directly from flash (incl. the non-zero-wait area)
 *   0 : CPU copies flash -> SRAM ping-pong buffers, DMA sends from SRAM
 *       (fallback in case DMA access to the non-zero-wait area misbehaves) */
#ifndef LCD_DMA_DIRECT_FLASH
#define LCD_DMA_DIRECT_FLASH 0
#endif

/* Size of each of the two DMA SRAM buffers (bytes, multiple of 4).
 * Used for color fills and the bounce mode; RAM cost = 2 x this. */
#ifndef LCD_DMA_BUF_SIZE
#define LCD_DMA_BUF_SIZE 1024u
#endif

/* ---- LCD control pins ---- */
#define LCD_GPIO         GPIOA            /* DC / RES / BLK */
#define LCD_DC_PIN       GPIO_Pin_9
#define LCD_RST_PIN      GPIO_Pin_8
#define LCD_BLK_PIN      GPIO_Pin_3
#define LCD_CS_GPIO      GPIOB
#define LCD_CS_PIN       GPIO_Pin_0

/* ---- Shared SPI1 bus (default pin mapping, no remap) ---- */
#define SPI_GPIO         GPIOA
#define SPI_SCK_PIN      GPIO_Pin_5
#define SPI_MISO_PIN     GPIO_Pin_6
#define SPI_MOSI_PIN     GPIO_Pin_7

/* ---- External SPI flash (AT25SF321B, 4MB = 128 slots of 32KB, see src/usb/proto.h) ---- */
#define FLASH_CS_GPIO        GPIOB
#define FLASH_CS_PIN         GPIO_Pin_1
#define FLASH_JEDEC_ID       0x1F8701u /* Renesas (Adesto), AT25SF321B */
#define FLASH_NAME           "AT25SF321B"

/* SPI1 clock while talking to the flash. Read Array (03h) is specified up to 55MHz
 * (AT25SF321B; the alternatives in HARDWARE_V2.md allow 50MHz or more).
 * /2 = 48MHz also sets SPI1->HSCR (high-speed RX). /4 = 24MHz is the conservative fallback.
 * `slides.py verify` re-reads every stored item and checks its CRC to test the setting. */
#ifndef FLASH_SPI_PRESCALER
#define FLASH_SPI_PRESCALER  SPI_BaudRatePrescaler_2
#endif

/* 1: flash reads use DMA1 Channel2 (RX) + Channel3 (TX dummy). 0: polling. */
#ifndef FLASH_USE_DMA
#define FLASH_USE_DMA        LCD_USE_DMA
#endif

/* ---- Backlight PWM (PA3 = TIM2_CH4, see backlight.c) ----
 * SW1 steps through BL_LEVELS_PERMILLE (duty in 1/1000) and wraps around;
 * BL_START_LEVEL (an index into it) is used at start-up. */
#define BL_PWM_HZ          20000u /* above the audible range */
#define BL_LEVELS_PERMILLE { 150u, 500u, 800u, 1000u }
#ifndef BL_START_LEVEL
#define BL_START_LEVEL     3u     /* 100% */
#endif

/* ---- Push switches (see buttons.h) ---- */
#define BTN_GPIO         GPIOA
#define BTN1_PIN         GPIO_Pin_0
#define BTN2_PIN         GPIO_Pin_1
#define BTN3_PIN         GPIO_Pin_2
/* 1: switch pulls the pin to GND (internal pull-up), 0: switch pulls it to 3.3V (pull-down) */
#ifndef BTN_ACTIVE_LOW
#define BTN_ACTIVE_LOW   1
#endif
#define BTN_DEBOUNCE_MS  20u /* a change must be stable this long */

/* ---- Battery voltage (battery.c): the NiMH cell on PA4 through 10k ohm ----
 * mV = ADC / 4095 * BATT_VDD_MV * BATT_DIV_NUM / BATT_DIV_DEN. BATT_VDD_MV is the 3.3V rail
 * (ADC reference = VDDA): measure it and set it here to correct the reading. A divider in
 * front of PA4 (none on V2) goes into BATT_DIV_NUM / BATT_DIV_DEN, e.g. 2 / 1 for 10k:10k. */
#define BATT_GPIO        GPIOA
#define BATT_PIN         GPIO_Pin_4
#define BATT_ADC_CHANNEL ADC_Channel_4
#ifndef BATT_VDD_MV
#define BATT_VDD_MV      3300u
#endif
#ifndef BATT_DIV_NUM
#define BATT_DIV_NUM     1u
#endif
#ifndef BATT_DIV_DEN
#define BATT_DIV_DEN     1u
#endif
#define BATT_SAMPLES     16u    /* conversions averaged per reading */
#ifndef BATT_LOW_MV
#define BATT_LOW_MV      1000u  /* the menu shows the voltage in the warning color below this */
#endif
#define BATT_REFRESH_MS  1000u  /* the menu reads the voltage again this often */
/* VBUS / 2 (2.5V with USB) as a digital input: high = powered from USB, no voltage shown */
#define VBUS_GPIO        GPIOA
#define VBUS_PIN         GPIO_Pin_10

/* ---- Settings menu (menu.c) ---- */
#ifndef MENU_HOLD_MS
#define MENU_HOLD_MS     1000u  /* SW1 held this long opens the menu (shorter: brightness) */
#endif
#ifndef MENU_TIMEOUT_MS
#define MENU_TIMEOUT_MS  30000u /* the menu closes after this long without a switch */
#endif

/* ---- Power saving (power.c) ----
 * Each saving has its own switch so it can be measured on its own; override them with
 * `defines = ...` in build.ninja, e.g. a baseline without any saving:
 *   defines = -DIDLE_SLEEP=0 -DFLASH_DPD=0 -DUNUSED_PINS_ANALOG=0 */
#ifndef IDLE_SLEEP
#define IDLE_SLEEP           1   /* WFI in the main loop while nothing is due */
#endif
#define IDLE_TICK_MS         2u  /* TIM3 wake-up tick while sleeping (max. sleep at a time) */
#ifndef FLASH_DPD
#define FLASH_DPD            1   /* external flash Deep Power-Down during long pauses */
#endif
#define FLASH_DPD_MIN_MS     100u /* "long": stills, built-in image; not between video frames */
#ifndef UNUSED_PINS_ANALOG
#define UNUSED_PINS_ANALOG   1   /* unconnected pins as analog inputs */
#endif
/* PD0 high = CPU awake (low = WFI), PD1 high = drawing a picture. For a power analyzer's
 * logic inputs (e.g. Nordic PPK2 D0/D1). */
#ifndef POWER_PROBE
#define POWER_PROBE          1
#endif
#define PROBE_GPIO           GPIOD
#define PROBE_AWAKE_PIN      GPIO_Pin_0
#define PROBE_DRAW_PIN       GPIO_Pin_1

/* ---- Slideshow ---- */
#define SLIDESHOW_INTERVAL_MS 5000u /* default; changeable over USB (0 = pause) */
#ifndef SLIDESHOW_MANUAL_MS
#define SLIDESHOW_MANUAL_MS  10000u /* an item picked with SW2 / SW3 stays this long */
#endif
#define SLIDESHOW_CHUNK       2048u /* flash -> SRAM -> LCD chunk size (bytes, multiple of 4) */

#endif /* CONFIG_H */
