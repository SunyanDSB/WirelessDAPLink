#pragma once

/*
 * Shared protocol definitions: version, status codes, message types, profiles.
 *
 * This header must stay free of Pico SDK / ESP-IDF dependencies. It is included
 * by the RP2040 firmware, both ESP-IDF firmwares and the host-side unit tests.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WL_PROTO_VER 0x01u

#define WL_NODE_ID_MIN 1u
#define WL_NODE_ID_MAX 5u

#define WL_CHANNEL_MIN 1u
#define WL_CHANNEL_MAX 5u

/* Status codes carried inside ACK-ish payloads. */
typedef enum {
    WL_OK = 0,
    WL_ERR = 1,
    WL_ERR_LEN = 2,
    WL_ERR_STATE = 3,
    WL_ERR_NOT_FOUND = 4,
    WL_ERR_TIMEOUT = 5,
    WL_ERR_UNSUPPORTED = 6,
    WL_ERR_NO_MEM = 7,
    WL_ERR_CRC = 8,
} wl_status_t;

/*
 * WMP message types.
 *
 * Where request and response share a type (0x05, 0x06, 0x07, 0x14), the
 * direction (SRC/DST) distinguishes them.
 */
typedef enum {
    WL_TYPE_HELLO = 0x01,
    WL_TYPE_HEARTBEAT = 0x02,

    WL_TYPE_DISCOVER_REQ = 0x03,
    WL_TYPE_DISCOVER_RPT = 0x04,
    WL_TYPE_BIND = 0x05,
    WL_TYPE_UNBIND = 0x06,
    WL_TYPE_RADIO_CFG = 0x07,

    WL_TYPE_SERIAL_DOWN = 0x10,
    WL_TYPE_SERIAL_UP = 0x11,
    WL_TYPE_SERIAL_MCAST = 0x12,
    WL_TYPE_TX_RESULT = 0x13,
    WL_TYPE_MODE_SET = 0x14,

    WL_TYPE_DAP_DATA = 0x20,
    WL_TYPE_DAP_ACK = 0x21,
    WL_TYPE_DAP_CTL = 0x22,

    WL_TYPE_NODE_EVENT = 0x30,

    WL_TYPE_CFG = 0x40,
    WL_TYPE_OTA = 0x50,

    WL_TYPE_LOG = 0x7F,
} wl_msg_type_t;

/* Wireless profiles reported in HELLO. */
typedef enum {
    WL_PROFILE_ESPNOW_2G4 = 0x01,
    WL_PROFILE_ESPNOW_5G = 0x02,
    WL_PROFILE_SLE = 0x03,
    WL_PROFILE_WIFI = 0x04,
} wl_profile_t;

/* HELLO capability bits. */
#define WL_CAP_BROADCAST (1u << 0)
#define WL_CAP_ENCRYPT (1u << 1)
#define WL_CAP_RSSI (1u << 2)
#define WL_CAP_TX_RESULT (1u << 3)
#define WL_CAP_NODE_OTA (1u << 4)
#define WL_CAP_LINK_EVENT (1u << 5)

#ifdef __cplusplus
}
#endif
