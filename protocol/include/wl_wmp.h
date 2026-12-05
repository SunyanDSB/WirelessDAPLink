#pragma once

/*
 * WMP (Wireless Module Protocol): RP2040 <-> wireless module <-> node.
 *
 * Frame format:
 *   A5 5A | VER 1B | TYPE 1B | SRC 1B | DST 1B | SEQ 2B | LEN 2B | PAYLOAD | CRC16 2B
 *
 * All multi-byte fields are little-endian. CRC is CRC-16/CCITT-FALSE
 * (poly 0x1021, init 0xFFFF, no reflection, no final xor) over the frame from
 * the first sync byte through the last payload byte.
 *
 * Implementations live in protocol/src/wl_wmp.c. This header has no SDK
 * dependency and is shared by the RP2040 firmware, the ESP-IDF firmwares and
 * the host unit tests.
 */

#include <stddef.h>
#include <stdint.h>

#include "wl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_WMP_SYNC0 0xA5u
#define WL_WMP_SYNC1 0x5Au
#define WL_WMP_VER WL_PROTO_VER

#define WL_WMP_HEADER_SIZE 10u /* sync(2) + ver,type,src,dst(4) + seq(2) + len(2) */
#define WL_WMP_CRC_SIZE 2u
#define WL_WMP_MAX_PAYLOAD 1024u
#define WL_WMP_MAX_FRAME (WL_WMP_HEADER_SIZE + WL_WMP_MAX_PAYLOAD + WL_WMP_CRC_SIZE)

/* Logical addresses. */
#define WL_ADDR_HOST 0x00u
#define WL_ADDR_MODULE 0x01u
#define WL_ADDR_NODE_BASE 0x10u
#define WL_ADDR_NODE_MASK 0x0Fu
#define WL_ADDR_NODE(id) ((uint8_t)(WL_ADDR_NODE_BASE | ((id) & WL_ADDR_NODE_MASK)))
#define WL_ADDR_NODE_ID(addr) ((uint8_t)((addr) & WL_ADDR_NODE_MASK))
#define WL_ADDR_BCAST 0xFEu

/* Physical address is opaque: 1..16 bytes (ESP-NOW uses 6, SLE 6, Wi-Fi varies). */
#define WL_PHYS_ADDR_MAX 16u

typedef struct {
    uint8_t len;
    uint8_t bytes[WL_PHYS_ADDR_MAX];
} wl_phys_addr_t;

/* One decoded frame. Payload is copied so it stays valid after the parser moves. */
typedef struct {
    uint8_t ver;
    uint8_t type;
    uint8_t src;
    uint8_t dst;
    uint16_t seq;
    uint16_t len;
    uint8_t payload[WL_WMP_MAX_PAYLOAD];
} wl_frame_t;

/* Streaming parser. Holds at most one maximum-size frame plus slack. */
typedef struct {
    uint8_t buf[WL_WMP_MAX_FRAME];
    size_t len;
} wl_parser_t;

/* BIND_REQ payload: channel | addr_len | addr | flags(optional, absent = 0) */
#define WL_BIND_FLAG_RESTORE 0x01u /* restore an existing binding, no pairing */

/* HELLO payload. */
typedef struct {
    uint8_t proto_ver;
    uint8_t profile_id;
    uint8_t max_nodes;
    uint8_t addr_len;
    uint16_t max_payload;
    uint16_t link_timeout_ms;
    uint16_t status_period_ms;
    uint32_t caps;
} wl_hello_t;

#define WL_HELLO_SIZE 14u

/* Little-endian helpers. */
void wl_put_u16le(uint8_t *p, uint16_t v);
uint16_t wl_get_u16le(const uint8_t *p);
void wl_put_u32le(uint8_t *p, uint32_t v);
uint32_t wl_get_u32le(const uint8_t *p);

/* CRC-16/CCITT-FALSE. */
uint16_t wl_crc16(const uint8_t *data, size_t len);

/* Physical address codec: len(1) + bytes(len). */
size_t wl_phys_addr_encode(uint8_t *out, size_t cap, const wl_phys_addr_t *addr);
int wl_phys_addr_decode(const uint8_t *buf, size_t len, wl_phys_addr_t *addr);

/* Frame encode. Returns the frame length, or 0 on invalid arguments/capacity. */
size_t wl_frame_encode(uint8_t *out, size_t cap, uint8_t ver, uint8_t type,
                       uint8_t src, uint8_t dst, uint16_t seq,
                       const void *payload, uint16_t payload_len);

/* Streaming parser. */
void wl_parser_init(wl_parser_t *p);

/* Append bytes; returns how many were kept. Drops oldest bytes on overflow. */
size_t wl_parser_feed(wl_parser_t *p, const uint8_t *data, size_t len);

/*
 * Extract one frame.
 * Returns 1 when a frame was produced, 0 when more bytes are needed.
 * Corrupt or oversized input is dropped one byte at a time and resynced.
 */
int wl_parser_next(wl_parser_t *p, wl_frame_t *out);

/* HELLO payload codec. */
size_t wl_hello_encode(uint8_t *out, size_t cap, const wl_hello_t *hello);
int wl_hello_decode(const uint8_t *buf, size_t len, wl_hello_t *hello);

/* TLV helpers (used by RADIO_CFG and future extensions). */
size_t wl_tlv_put(uint8_t *out, size_t cap, uint8_t type, const void *value,
                  uint8_t value_len);

/*
 * Iterate TLVs. Set *offset to 0 before the first call.
 * Returns 1 for one TLV, 0 at the end, -1 if the buffer is malformed.
 */
int wl_tlv_next(const uint8_t *buf, size_t len, size_t *offset, uint8_t *type,
                const uint8_t **value, uint8_t *value_len);

int wl_tlv_get(const uint8_t *buf, size_t len, uint8_t type,
               const uint8_t **value, uint8_t *value_len);

#ifdef __cplusplus
}
#endif
