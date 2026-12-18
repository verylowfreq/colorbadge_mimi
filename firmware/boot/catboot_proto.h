/*
 * catboot_proto.h - CAT Bootloader 2: memory map, entry marks and USB protocol.
 * Shared by the bootloader (boot/), the application (src/bootreq.c) and documented for the
 * host tools (host/catboot.py, catupload). SDK-independent: only <stdint.h>.
 *
 * Internal flash (CH32V203K8, 224KB physical, CPU alias at 0x00000000):
 *   0x08000000 - 0x08000FFF  CAT Bootloader (4KB, never erased or written by itself)
 *   0x08001000 - 0x0800FFFF  application code (zero-wait area)
 *   0x08010000 - 0x08037FFF  non-zero-wait area (application data)
 *   0x1FFF8000 -             factory bootloader, SFDP, option bytes (never touched)
 *
 * Entering the bootloader (checked at every reset, in this order):
 *   1. BKP_DATAR10 == CATBOOT_MAGIC_BOOT (the application, or RESET with len=1, wrote it)
 *   2. PA0 (SW1) is low
 *   3. no application (the first word at CATBOOT_APP_START is erased)
 *   4. two NRST resets within CATBOOT_DOUBLE_RESET_MS (power-on, software and watchdog
 *      resets never count)
 * Otherwise it jumps to CATBOOT_APP_START (CPU address 0x00001000).
 *
 * USB: VID:PID F055:6585, vendor-class interface, WinUSB via MS OS 2.0, Bulk EP 0x01 OUT and
 * 0x81 IN (64 bytes). Every 64-byte request gets one 64-byte response. WRITE has two:
 *   request -> response (OK = send the data now, else nothing is sent)
 *           -> `len` data bytes on EP 0x01 -> response after the pages are programmed.
 * The host should clear the halt of both endpoints after opening the device: the device then
 * drops a half-received WRITE and a stale response, and both sides restart at DATA0.
 */
#ifndef CATBOOT_PROTO_H
#define CATBOOT_PROTO_H

#include <stdint.h>

/* ---- Memory map ---- */
#define CATBOOT_FLASH_BASE   0x08000000u
#define CATBOOT_SIZE         0x1000u                             /* the bootloader itself */
#define CATBOOT_APP_START    (CATBOOT_FLASH_BASE + CATBOOT_SIZE) /* 0x08001000            */
#define CATBOOT_FLASH_END    0x08038000u                         /* 64KB + 160KB          */
#define CATBOOT_ALIAS_END    (CATBOOT_FLASH_END - CATBOOT_FLASH_BASE) /* 0x00000000 alias */
#define CATBOOT_PAGE_SIZE    256u                                /* erase/program unit    */
#define CATBOOT_WRITE_MAX    4096u                               /* bytes per WRITE       */
#define CATBOOT_ERASED_WORD  0xE339E339u                         /* erased flash reads so */

/* ---- Entry marks in BKP_DATAR10 (16 bit, kept over system and NRST resets) ---- */
#define CATBOOT_BKP_DATAR10  0x40006C28u
#define CATBOOT_MAGIC_BOOT   0x624Cu   /* stay in the bootloader (same value as CATBootloader 1) */
#define CATBOOT_MAGIC_ARMED  0xD8E5u   /* first NRST reset seen, waiting for a second one       */
#define CATBOOT_DOUBLE_RESET_MS 500u

/* ---- USB ---- */
#define CATBOOT_VID          0xF055u
#define CATBOOT_PID          0x6585u
#define CATBOOT_BCD_DEVICE   0x0200u
#define CATBOOT_EP_OUT       0x01u
#define CATBOOT_EP_IN        0x81u
#define CATBOOT_PACKET       64u

#define CATBOOT_PROTO_VERSION 2u
#define CATBOOT_VERSION       0x0200u  /* bootloader firmware version (BCD-ish major.minor) */
#define CATBOOT_INFO_MAGIC    0x42544143u /* "CATB" */

/* Commands (0x10..: no overlap with CATBootloader 1 opcodes 1..9) */
#define CATBOOT_CMD_INFO   0x10u /* -> data: catboot_info_t                                  */
#define CATBOOT_CMD_READ   0x11u /* addr, len <= 56 -> data                                  */
#define CATBOOT_CMD_CRC32  0x12u /* addr, len -> value = zlib CRC-32                          */
#define CATBOOT_CMD_ERASE  0x13u /* addr, len: 256-byte aligned, inside the application area */
#define CATBOOT_CMD_WRITE  0x14u /* addr, len: 256-byte aligned, len <= 4096. After an OK
                                    response, len data bytes; each page is then erased,
                                    programmed and compared, and a second response follows  */
#define CATBOOT_CMD_RESET  0x15u /* len = 0: start the application, 1: restart the bootloader.
                                    Answered first; the device resets after the answer.      */

/* Response status. 1 is not used: CATBootloader 1 answered RESP_OK = 1 in the same byte, so
 * an old host tool never mistakes an answer of this bootloader for success. */
#define CATBOOT_ST_OK         0u
#define CATBOOT_ST_BAD_CMD    0x7Fu
#define CATBOOT_ST_BAD_ADDR   2u /* outside the flash, or not aligned          */
#define CATBOOT_ST_PROTECTED  3u /* would erase/write the bootloader            */
#define CATBOOT_ST_BAD_LEN    4u
#define CATBOOT_ST_FLASH_ERR  5u /* WRPRTERR or timeout; value = address        */
#define CATBOOT_ST_VERIFY_ERR 6u /* read-back mismatch; value = address         */
#define CATBOOT_ST_NO_APP     7u /* RESET to the application, but there is none */

/* Why the bootloader is running (catboot_info_t.reason) */
#define CATBOOT_REASON_MARK   1u
#define CATBOOT_REASON_PA0    2u
#define CATBOOT_REASON_NO_APP 3u
#define CATBOOT_REASON_DOUBLE 4u

typedef struct __attribute__((packed)) {
    uint8_t  cmd;
    uint8_t  seq;          /* echoed in the response        */
    uint8_t  reserved[2];
    uint32_t addr;         /* 0x08xxxxxx or the 0x0 alias   */
    uint32_t len;
    uint8_t  pad[52];
} catboot_req_t;
_Static_assert(sizeof(catboot_req_t) == CATBOOT_PACKET, "catboot_req_t size");

typedef struct __attribute__((packed)) {
    uint8_t  status;       /* CATBOOT_ST_xxx                */
    uint8_t  cmd;
    uint8_t  seq;
    uint8_t  reserved;
    uint32_t value;
    uint8_t  data[56];
} catboot_resp_t;
_Static_assert(sizeof(catboot_resp_t) == CATBOOT_PACKET, "catboot_resp_t size");

typedef struct __attribute__((packed)) {
    uint32_t magic;        /* CATBOOT_INFO_MAGIC            */
    uint8_t  proto;        /* CATBOOT_PROTO_VERSION         */
    uint8_t  reason;       /* CATBOOT_REASON_xxx            */
    uint16_t version;      /* CATBOOT_VERSION               */
    uint32_t boot_size;    /* CATBOOT_SIZE                  */
    uint32_t app_start;    /* CATBOOT_APP_START             */
    uint32_t flash_end;    /* CATBOOT_FLASH_END             */
    uint16_t page_size;    /* CATBOOT_PAGE_SIZE             */
    uint16_t write_max;    /* CATBOOT_WRITE_MAX             */
    uint16_t flash_kb;     /* ESIG FLACAP (0x1FFFF7E0)      */
    uint16_t reserved;
    uint32_t chip_id;      /* 0x1FFFF704                    */
    uint32_t uid[3];       /* 0x1FFFF7E8.. (chip unique ID) */
} catboot_info_t;
_Static_assert(sizeof(catboot_info_t) == 44, "catboot_info_t size");

#endif /* CATBOOT_PROTO_H */
