#pragma once

/*
 * Air frames used between the ESP-NOW bridge and its nodes.
 *
 * Data plane frames are plain WMP frames (sync A5 5A) carried unchanged as the
 * ESP-NOW payload. Control frames use this small wrapper (sync C3 3C) so both
 * sides can tell them apart by the first two bytes:
 *
 *   C3 3C | VER 1B | TYPE 1B | LEN 1B | PAYLOAD | CRC16 2B (LE)
 *
 * CRC-16/CCITT-FALSE over sync through payload, same as WMP.
 * Broadcast frames (ANNOUNCE, PAIR_ASSIGN, PAIR_ACK) are unencrypted;
 * heartbeat and data are unicast and use the derived LMK.
 */

#include <stddef.h>
#include <stdint.h>

#include "wl_wmp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_AIR_SYNC0 0xC3u
#define WL_AIR_SYNC1 0x3Cu
#define WL_AIR_VER 0x01u
#define WL_AIR_HEADER_SIZE 5u /* sync(2) + ver + type + len */
#define WL_AIR_CRC_SIZE 2u
#define WL_AIR_MAX_PAYLOAD 64u
#define WL_AIR_MAX_FRAME (WL_AIR_HEADER_SIZE + WL_AIR_MAX_PAYLOAD + WL_AIR_CRC_SIZE)

/* ESP-NOW v1 payload limit is 250 B; keep WMP frames below it on the air. */
#define WL_AIR_WMP_MAX 200u

typedef enum {
    WL_AIR_ANNOUNCE = 0x01,
    WL_AIR_PAIR_ASSIGN = 0x02,
    WL_AIR_PAIR_ACK = 0x03,
    WL_AIR_PAIR_CLEAR = 0x04,
    WL_AIR_HEARTBEAT = 0x05,
} wl_air_type_t;

/* ANNOUNCE payload (8 B): proto_ver, model, fw_ver(2, LE), caps, reserved(3). */
#define WL_AIR_ANNOUNCE_LEN 8u
#define WL_AIR_MODEL_NODE 0x01u

/* PAIR_ASSIGN payload (4 B): node_id, channel, reserved(2). */
#define WL_AIR_PAIR_ASSIGN_LEN 4u

/* PAIR_ACK payload (2 B): node_id, status. */
#define WL_AIR_PAIR_ACK_LEN 2u

/* HEARTBEAT payload (4 B): state, queue_pct, drop_16 (BE). */
#define WL_AIR_HEARTBEAT_LEN 4u

typedef struct {
    uint8_t ver;
    uint8_t type;
    uint8_t len;
    uint8_t payload[WL_AIR_MAX_PAYLOAD];
} wl_air_t;

/* Encode a control frame. Returns the frame length, or 0 on bad arguments. */
size_t wl_air_encode(uint8_t *out, size_t cap, uint8_t type, const void *payload,
                     uint8_t len);

/* 1 = decoded a valid frame, 0 = not an air frame / too short, -1 = CRC error. */
int wl_air_decode(const uint8_t *buf, size_t len, wl_air_t *out);

/* True when the payload starts with the WMP sync. */
int wl_air_is_wmp(const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif
