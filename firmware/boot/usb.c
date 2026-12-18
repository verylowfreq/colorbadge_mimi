/*
 * usb.c - CAT Bootloader 2: a small polled USBD (FSDEV) device.
 *
 * Same register handling as the application's src/usb/usbd.c (usbd_hw.h helpers), cut down
 * to what a bootloader needs and polled from the main loop (no interrupt, no vector table):
 *  - EP0: GET_DESCRIPTOR (device, configuration, string 0-3, BOS), SET_ADDRESS,
 *    SET/GET_CONFIGURATION, GET_STATUS, CLEAR_FEATURE(ENDPOINT_HALT), SET/GET_INTERFACE,
 *    the Microsoft OS 2.0 descriptor set (vendor request, makes Windows load WinUSB).
 *    Requests with an OUT data stage are stalled (none are needed).
 *  - EP1: Bulk OUT 0x01 and IN 0x81, 64 bytes.
 */
#include <stdint.h>
#include <stdbool.h>
#include "ch32v203_regs.h"
#include "usbd_hw.h"
#include "usb_std.h"
#include "catboot_proto.h"
#include "usb.h"

#define EP0_SIZE        64u
#define MS_VENDOR_CODE  0x20u

/* PMA: BTABLE 0x000, EP0 OUT 0x040, EP0 IN 0x080, EP1 OUT 0x0C0, EP1 IN 0x100 */
#define PMA_EP0_RX      0x040u
#define PMA_EP0_TX      0x080u
#define PMA_EP1_RX      0x0C0u
#define PMA_EP1_TX      0x100u

/* ------------------------------------------------------------------ */
/* Descriptors                                                         */
/* ------------------------------------------------------------------ */
static const uint8_t desc_device[18] = {
    18, USB_DESC_DEVICE, U16_LE(0x0201), /* 2.01: Windows asks for the BOS */
    0x00, 0x00, 0x00, EP0_SIZE,
    U16_LE(CATBOOT_VID), U16_LE(CATBOOT_PID), U16_LE(CATBOOT_BCD_DEVICE),
    1, 2, 3, 1,
};

#define CONFIG_TOTAL_LEN (9 + 9 + 7 + 7)
static const uint8_t desc_config[CONFIG_TOTAL_LEN] = {
    9, USB_DESC_CONFIGURATION, U16_LE(CONFIG_TOTAL_LEN), 1, 1, 0, 0x80, 50,
    9, USB_DESC_INTERFACE, 0, 0, 2, 0xFF, 0x00, 0x00, 0,
    7, USB_DESC_ENDPOINT, CATBOOT_EP_OUT, USB_EP_ATTR_BULK, U16_LE(CATBOOT_PACKET), 0,
    7, USB_DESC_ENDPOINT, CATBOOT_EP_IN, USB_EP_ATTR_BULK, U16_LE(CATBOOT_PACKET), 0,
};

#define W(c) (uint8_t)(c), 0
#define MSOS20_TOTAL_LEN (10 + 20 + 132)
static const uint8_t desc_ms_os_20[MSOS20_TOTAL_LEN] = {
    U16_LE(10), U16_LE(MS_OS_20_SET_HEADER_DESCRIPTOR), U32_LE(MS_OS_20_WINDOWS_VERSION_8_1),
    U16_LE(MSOS20_TOTAL_LEN),
    U16_LE(20), U16_LE(MS_OS_20_FEATURE_COMPATIBLE_ID),
    'W', 'I', 'N', 'U', 'S', 'B', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    U16_LE(132), U16_LE(MS_OS_20_FEATURE_REG_PROPERTY), U16_LE(7), U16_LE(42),
    W('D'), W('e'), W('v'), W('i'), W('c'), W('e'), W('I'), W('n'), W('t'), W('e'), W('r'),
    W('f'), W('a'), W('c'), W('e'), W('G'), W('U'), W('I'), W('D'), W('s'), W(0),
    U16_LE(80),
    /* {3E7E0711-DF3B-4158-A32F-E5951B2AB9A1} (the interface GUID of CATBootloader 1) */
    W('{'), W('3'), W('E'), W('7'), W('E'), W('0'), W('7'), W('1'), W('1'), W('-'), W('D'),
    W('F'), W('3'), W('B'), W('-'), W('4'), W('1'), W('5'), W('8'), W('-'), W('A'), W('3'),
    W('2'), W('F'), W('-'), W('E'), W('5'), W('9'), W('5'), W('1'), W('B'), W('2'), W('A'),
    W('B'), W('9'), W('A'), W('1'), W('}'), W(0), W(0),
};
_Static_assert(sizeof(desc_ms_os_20) == 0xA2, "MS OS 2.0 descriptor set size");

#define BOS_TOTAL_LEN (5 + 28)
static const uint8_t desc_bos[BOS_TOTAL_LEN] = {
    5, USB_DESC_BOS, U16_LE(BOS_TOTAL_LEN), 1,
    28, USB_DESC_DEVICE_CAPABILITY, USB_DEVCAP_PLATFORM, 0,
    0xDF, 0x60, 0xDD, 0xD8, 0x89, 0x45, 0xC7, 0x4C, /* MS OS 2.0 platform UUID */
    0x9C, 0xD2, 0x65, 0x9D, 0x9E, 0x64, 0x8A, 0x9F,
    U32_LE(MS_OS_20_WINDOWS_VERSION_8_1), U16_LE(MSOS20_TOTAL_LEN), MS_VENDOR_CODE, 0,
};

/* Strings 1, 2 (ASCII, NUL separated); 3 = serial number from the chip unique ID */
static const char str_ascii[] = "CAT\0CAT Bootloader";

/* ------------------------------------------------------------------ */
/* EPR access. One out-of-line helper instead of the inline ones of     */
/* usbd_hw.h (same write rules): toggle bits in `mask` are driven to    */
/* `want`, CTR bits not in `keep_ctr` are cleared (write 0).            */
/* ------------------------------------------------------------------ */
static void __attribute__((noinline)) epr_write(unsigned ep, uint32_t mask, uint32_t want,
                                                uint32_t keep_ctr)
{
    uint32_t r = USBD_EPR(ep);
    USBD_EPR(ep) = (r & EP_RW_BITS) | keep_ctr | ((r ^ want) & mask);
}
#define CTR_BOTH          (EP_CTR_RX | EP_CTR_TX)
#define stat_tx(ep, s)    epr_write(ep, EP_STAT_TX, (uint32_t)(s) << EP_STAT_TX_SHIFT, CTR_BOTH)
#define stat_rx(ep, s)    epr_write(ep, EP_STAT_RX, (uint32_t)(s) << EP_STAT_RX_SHIFT, CTR_BOTH)
#define stat_rxtx(ep, r, t)                                                                  \
    epr_write(ep, EP_STAT_RX | EP_STAT_TX,                                                   \
              ((uint32_t)(r) << EP_STAT_RX_SHIFT) | ((uint32_t)(t) << EP_STAT_TX_SHIFT),     \
              CTR_BOTH)
#define clear_ctr_rx(ep)  epr_write(ep, 0, 0, EP_CTR_TX)
#define clear_ctr_tx(ep)  epr_write(ep, 0, 0, EP_CTR_RX)
#define dtog0_rx(ep)      epr_write(ep, EP_DTOG_RX, 0, CTR_BOTH)
#define dtog0_tx(ep)      epr_write(ep, EP_DTOG_TX, 0, CTR_BOTH)

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */
enum { EP0_IDLE, EP0_DATA_IN, EP0_STATUS_OUT, EP0_STATUS_IN, EP0_STALLED };

static usb_setup_t    req;
static uint8_t        ep0_state;
static const uint8_t *in_ptr;
static uint16_t       in_left;
static bool           in_zlp;
static uint8_t        pending_addr;
static uint8_t        configuration;
static uint8_t        ep0_buf[EP0_SIZE];

volatile uint8_t usb_epoch;
static bool      rx_ready;
static bool      tx_busy;

/* ------------------------------------------------------------------ */
/* EP1                                                                 */
/* ------------------------------------------------------------------ */
static void ep1_setup(bool on)
{
    rx_ready = false;
    tx_busy  = false;
    usb_epoch++;
    if (on) {
        BT_ADDR_TX(1)  = PMA_EP1_TX;
        BT_COUNT_TX(1) = 0;
        BT_ADDR_RX(1)  = PMA_EP1_RX;
        BT_COUNT_RX(1) = bt_rx_size(CATBOOT_PACKET);
        ep_init(1, EP_TYPE_BULK | 1u, EP_STAT_VALID, EP_STAT_NAK); /* ready for a request */
    } else {
        ep_init(1, 1u, EP_STAT_DISABLED, EP_STAT_DISABLED);
    }
}

int usb_rx(uint8_t *dst)
{
    if (!rx_ready)
        return -1;
    uint16_t n = BT_COUNT_RX(1) & BT_COUNT_MASK;
    if (n > CATBOOT_PACKET)
        n = CATBOOT_PACKET;
    pma_read(PMA_EP1_RX, dst, n);
    rx_ready = false;
    stat_rx(1, EP_STAT_VALID);
    return n;
}

bool usb_tx_busy(void)
{
    return tx_busy;
}

void usb_tx(const void *src, uint16_t len)
{
    pma_write(PMA_EP1_TX, (const uint8_t *)src, len);
    BT_COUNT_TX(1) = len;
    tx_busy = true;
    stat_tx(1, EP_STAT_VALID);
}

/* ------------------------------------------------------------------ */
/* EP0                                                                 */
/* ------------------------------------------------------------------ */
static void ep0_send_next(void)
{
    uint16_t n = in_left > EP0_SIZE ? EP0_SIZE : in_left;
    pma_write(PMA_EP0_TX, in_ptr, n);
    BT_COUNT_TX(0) = n;
    in_ptr += n;
    in_left -= n;
    if (n < EP0_SIZE)
        in_zlp = false;
    stat_tx(0, EP_STAT_VALID);
}

static void ep0_reply(const uint8_t *data, uint16_t len)
{
    if (len > req.wLength)
        len = req.wLength;
    in_ptr    = data;
    in_left   = len;
    in_zlp    = len < req.wLength && (len % EP0_SIZE) == 0;
    ep0_state = EP0_DATA_IN;
    ep0_send_next();
}

static void ep0_go_idle(void)
{
    ep0_state = EP0_IDLE;
    stat_rxtx(0, EP_STAT_VALID, EP_STAT_NAK);
}

static uint16_t string_desc(uint8_t index)
{
    uint8_t *b = ep0_buf;
    uint16_t n = 2;
    if (index == 0) {
        b[2] = 0x09; /* English (US) */
        b[3] = 0x04;
        n    = 4;
    } else if (index == 3) {
        const uint8_t *id = (const uint8_t *)0x1FFFF7E8u; /* 12-byte unique ID */
        for (unsigned i = 0; i < 24; i++) {
            uint8_t v = (uint8_t)((id[i >> 1] >> ((i & 1) ? 0 : 4)) & 0xFu);
            b[n]      = (uint8_t)(v < 10 ? '0' + v : 'A' - 10 + v);
            b[n + 1]  = 0;
            n += 2;
        }
    } else if (index <= 2) {
        const char *s = str_ascii;
        if (index == 2)
            s += 4; /* past "CAT\0" */
        while (*s) {
            b[n]     = (uint8_t)*s++;
            b[n + 1] = 0;
            n += 2;
        }
    } else {
        return 0;
    }
    b[0] = (uint8_t)n;
    b[1] = USB_DESC_STRING;
    return n;
}

/* true: handled (an IN reply may have been queued); false: STALL */
static bool ep0_request(void)
{
    const uint8_t *data = ep0_buf; /* IN reply, if len != 0 */
    uint16_t       len  = 0;

    if ((req.bmRequestType & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_VENDOR) {
        if (req.bRequest != MS_VENDOR_CODE || req.wIndex != MS_OS_20_DESCRIPTOR_INDEX)
            return false;
        data = desc_ms_os_20;
        len  = sizeof(desc_ms_os_20);
    } else if ((req.bmRequestType & USB_REQ_TYPE_MASK) != USB_REQ_TYPE_STANDARD) {
        return false;
    } else {
        ep0_buf[0] = 0;
        ep0_buf[1] = 0;
        switch (req.bRequest) {
        case USB_REQ_GET_DESCRIPTOR:
            switch (req.wValue >> 8) {
            case USB_DESC_DEVICE:
                data = desc_device;
                len  = sizeof(desc_device);
                break;
            case USB_DESC_CONFIGURATION:
                data = desc_config;
                len  = sizeof(desc_config);
                break;
            case USB_DESC_BOS:
                data = desc_bos;
                len  = sizeof(desc_bos);
                break;
            case USB_DESC_STRING:
                len = string_desc((uint8_t)req.wValue);
                break;
            }
            if (len == 0)
                return false;
            break;
        case USB_REQ_SET_ADDRESS:
            pending_addr = (uint8_t)(req.wValue & 0x7F);
            break;
        case USB_REQ_SET_CONFIGURATION:
            if (req.wValue > 1)
                return false;
            configuration = (uint8_t)req.wValue;
            ep1_setup(configuration != 0);
            break;
        case USB_REQ_GET_CONFIGURATION:
            ep0_buf[0] = configuration;
            len        = 1;
            break;
        case USB_REQ_GET_INTERFACE:
            len = 1;
            break;
        case USB_REQ_GET_STATUS: /* bus powered, no remote wakeup, endpoints never halted */
            len = 2;
            break;
        case USB_REQ_CLEAR_FEATURE:
            /* ENDPOINT_HALT on EP1 (pipe reset by the host): back to DATA0, drop what was
             * going on (half-received WRITE, unread response) */
            if ((req.bmRequestType & USB_REQ_RCPT_MASK) == USB_REQ_RCPT_ENDPOINT &&
                (req.wIndex & 0x0F) == 1 && configuration) {
                usb_epoch++;
                if (req.wIndex & 0x80) {
                    tx_busy = false;
                    dtog0_tx(1);
                    stat_tx(1, EP_STAT_NAK);
                } else {
                    rx_ready = false;
                    dtog0_rx(1);
                    stat_rx(1, EP_STAT_VALID);
                }
            }
            break;
        case USB_REQ_SET_INTERFACE:
            break; /* alternate setting 0 only; anything else is harmless to accept */
        default:
            return false;
        }
    }
    if (len)
        ep0_reply(data, len);
    return true;
}

static void ep0_on_setup(void)
{
    uint16_t count = BT_COUNT_RX(0) & BT_COUNT_MASK;
    pma_read(PMA_EP0_RX, (uint8_t *)&req, 8);
    clear_ctr_rx(0);
    pending_addr = 0;
    stat_rxtx(0, EP_STAT_NAK, EP_STAT_NAK);

    /* No OUT data stages are supported */
    bool out_data = !(req.bmRequestType & USB_REQ_DIR_IN) && req.wLength != 0;
    ep0_state = EP0_IDLE;
    if (count != 8 || out_data || !ep0_request()) {
        ep0_state = EP0_STALLED;
        stat_rxtx(0, EP_STAT_STALL, EP_STAT_STALL);
        return;
    }
    if (ep0_state != EP0_DATA_IN) { /* no data stage: status IN (zero-length) */
        if (req.wLength != 0) {     /* IN request that gave no data */
            ep0_state = EP0_STALLED;
            stat_rxtx(0, EP_STAT_STALL, EP_STAT_STALL);
            return;
        }
        BT_COUNT_TX(0) = 0;
        ep0_state      = EP0_STATUS_IN;
        stat_tx(0, EP_STAT_VALID);
    }
}

static void ep0_on_in(void)
{
    clear_ctr_tx(0);
    if (ep0_state == EP0_DATA_IN) {
        if (in_left > 0 || in_zlp) {
            ep0_send_next();
        } else {
            ep0_state = EP0_STATUS_OUT;
            stat_rx(0, EP_STAT_VALID);
        }
    } else if (ep0_state == EP0_STATUS_IN) {
        if (pending_addr)
            USBD_DADDR = DADDR_EF | pending_addr;
        pending_addr = 0;
        ep0_go_idle();
    }
}

static void ep0_on_out(void)
{
    clear_ctr_rx(0);
    /* CH32: a CONTROL endpoint takes OUT data even while stalled; stay stalled then */
    if (ep0_state == EP0_STALLED)
        stat_rxtx(0, EP_STAT_STALL, EP_STAT_STALL);
    else
        ep0_go_idle(); /* status OUT (or an early one) */
}

static void bus_reset(void)
{
    USBD_BTABLE    = BTABLE_OFFSET;
    BT_ADDR_TX(0)  = PMA_EP0_TX;
    BT_COUNT_TX(0) = 0;
    BT_ADDR_RX(0)  = PMA_EP0_RX;
    BT_COUNT_RX(0) = bt_rx_size(EP0_SIZE);
    ep_init(0, EP_TYPE_CONTROL, EP_STAT_VALID, EP_STAT_NAK);
    ep0_state     = EP0_IDLE;
    pending_addr  = 0;
    configuration = 0;
    ep1_setup(false);
    USBD_DADDR = DADDR_EF;
}

/* ------------------------------------------------------------------ */
/* Polling                                                             */
/* ------------------------------------------------------------------ */
void usb_poll(void)
{
    for (;;) {
        uint32_t istr = USBD_ISTR;
        if (istr & ISTR_RESET) {
            ISTR_CLEAR(ISTR_RESET);
            bus_reset();
            continue;
        }
        if (!(istr & ISTR_CTR))
            return;
        unsigned ep  = istr & ISTR_EP_ID;
        uint32_t epr = USBD_EPR(ep);
        if (ep == 0) {
            if ((epr & EP_CTR_RX) && (epr & EP_SETUP)) {
                if (epr & EP_CTR_TX)
                    clear_ctr_tx(0);
                ep0_on_setup();
                continue;
            }
            if (epr & EP_CTR_TX)
                ep0_on_in();
            if (epr & EP_CTR_RX)
                ep0_on_out();
        } else {
            /* EP1. After CTR_RX the hardware NAKs further OUT packets until re-armed. */
            if (epr & EP_CTR_RX) {
                clear_ctr_rx(ep);
                rx_ready = true;
            }
            if (epr & EP_CTR_TX) {
                clear_ctr_tx(ep);
                tx_busy = false;
            }
        }
    }
}

void usb_init(void)
{
    /* Runs once after a reset (registers at their reset values; GPIOA clock already on).
     * D-/D+ (PA11/PA12) as push-pull outputs, driven low until the USBD takes them. */
    GPIO_CFGHR(GPIOA_BASE) = (GPIO_CFGHR(GPIOA_BASE) & ~0x000FF000u) |
                             (GPIO_CFG_OUT_PP_50M << 12) | (GPIO_CFG_OUT_PP_50M << 16);
    RCC_APB1PCENR |= RCC_USBEN;
    USBD_CNTR = CNTR_FRES;
    for (volatile unsigned i = 0; i < 100u; i++) /* a few us in reset */
        ;
    USBD_CNTR = 0; /* polled: no interrupt sources enabled. BTABLE/DADDR: see bus_reset() */
    USBD_ISTR = 0;
    EXTEN_CTR |= EXTEN_USBD_PU;
}

void usb_detach(void)
{
    EXTEN_CTR &= ~EXTEN_USBD_PU;
}
