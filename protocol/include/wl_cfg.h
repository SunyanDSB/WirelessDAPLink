#pragma once

/*
 * Configuration-port protocol: PC <-> RP2040.
 *
 * Wire format (inherited from WirelessSerial, byte-compatible):
 *   AA 55 | CMD 1B | SEQ 1B | LEN 2B big-endian | DATA 0..1024 | CRC16 2B big-endian
 *
 * CRC-16/CCITT-FALSE over everything from AA through the last DATA byte.
 * Only the command table below is extended; existing commands and their byte
 * order must not change.
 */

#include <stdint.h>

#include "wl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_CFG_SYNC0 0xAAu
#define WL_CFG_SYNC1 0x55u

#define WL_CFG_HEADER_SIZE 6u /* sync(2) + cmd + seq + len(2, BE) */
#define WL_CFG_CRC_SIZE 2u
#define WL_CFG_MAX_PAYLOAD 1024u
#define WL_CFG_MAX_FRAME (WL_CFG_HEADER_SIZE + WL_CFG_MAX_PAYLOAD + WL_CFG_CRC_SIZE)

#define WL_CFG_CHANNEL_COUNT 5u

/* GET_INFO_RSP: 7 bytes (legacy) + 3 bytes (v2). */
#define WL_CFG_INFO_RSP_LEN 10u
/* CH_STATUS_RPT. */
#define WL_CFG_STATUS_RPT_LEN 11u
/* SCAN_RESULT without the optional name. */
#define WL_CFG_SCAN_RESULT_MIN_LEN 11u

/* Commands and responses. Values <= 0x7F are requests, >= 0x80 are reports. */
typedef enum {
    WL_CFG_CMD_GET_INFO = 0x01,
    WL_CFG_CMD_SCAN_START = 0x02,
    WL_CFG_CMD_BIND = 0x03,
    WL_CFG_CMD_UNBIND = 0x04,
    WL_CFG_CMD_GET_STATUS = 0x05,
    WL_CFG_CMD_CFG_WRITE = 0x06,
    WL_CFG_CMD_CFG_READ = 0x07,
    WL_CFG_CMD_SERIAL_MCAST = 0x08,
    WL_CFG_CMD_RADIO_GET = 0x09,
    WL_CFG_CMD_RADIO_SET = 0x0A,
    WL_CFG_CMD_FACTORY_RESET = 0x0B,
    WL_CFG_CMD_REBOOT = 0x0C,
    WL_CFG_CMD_DAP_SELECT = 0x0D,
    WL_CFG_CMD_DAP_RELEASE = 0x0E,

    WL_CFG_RSP_ACK = 0x80,
    WL_CFG_RSP_INFO = 0x81,
    WL_CFG_RSP_SCAN_RESULT = 0x82,
    WL_CFG_RSP_STATUS = 0x85,
    WL_CFG_RSP_CFG_READ = 0x87,
    WL_CFG_RSP_RADIO = 0x89,
    WL_CFG_RSP_DAP_STATUS = 0x8D,
    WL_CFG_RSP_ERROR = 0x8F,
} wl_cfg_cmd_t;

/* ACK status byte. 3 matches the remote-side "not allowed" so both read alike. */
typedef enum {
    WL_CFG_ACK_OK = 0,
    WL_CFG_ACK_FAIL = 1,
    WL_CFG_ACK_NOT_ALLOWED = 3,
} wl_cfg_ack_t;

/* Channel state in CH_STATUS_RPT and GET_INFO. */
typedef enum {
    WL_CFG_CH_UNBOUND = 0,
    WL_CFG_CH_ONLINE = 1,
    WL_CFG_CH_OFFLINE = 2,
} wl_cfg_ch_state_t;

/* DAP session state in DAP_STATUS_RPT. */
typedef enum {
    WL_CFG_DAP_IDLE = 0,
    WL_CFG_DAP_STARTING = 1,
    WL_CFG_DAP_ACTIVE = 2,
    WL_CFG_DAP_STOPPING = 3,
    WL_CFG_DAP_FAILED = 4,
} wl_cfg_dap_state_t;

/* DAP failure reasons. */
typedef enum {
    WL_CFG_DAP_ERR_NONE = 0,
    WL_CFG_DAP_ERR_NODE_OFFLINE = 1,
    WL_CFG_DAP_ERR_NODE_REJECT = 2,
    WL_CFG_DAP_ERR_TIMEOUT = 3,
    WL_CFG_DAP_ERR_BUSY = 4,
} wl_cfg_dap_error_t;

/* Parameter ID: [4-bit target][12-bit item]. Target 0 = near end, 1..5 = node. */
#define WL_CFG_PID_TARGET_MASK 0xF000u
#define WL_CFG_PID_ITEM_MASK 0x0FFFu
#define WL_CFG_PID_TARGET_SELF 0x0u
#define WL_CFG_PID_TARGET_ALL 0xFu

#define WL_CFG_PID(channel, item) \
    ((uint16_t)((((uint16_t)(channel) & 0x0Fu) << 12) | ((uint16_t)(item) & 0x0FFFu)))
#define WL_CFG_PID_TARGET(pid) ((uint8_t)(((uint16_t)(pid) >> 12) & 0x0Fu))
#define WL_CFG_PID_ITEM(pid) ((uint16_t)((uint16_t)(pid) & WL_CFG_PID_ITEM_MASK))

/* Remote-node parameter items. */
#define WL_CFG_PID_UART_BAUD 0x0005u
#define WL_CFG_PID_UART_FORMAT 0x0006u
#define WL_CFG_PID_COMMIT 0x00FFu

#ifdef __cplusplus
}
#endif
