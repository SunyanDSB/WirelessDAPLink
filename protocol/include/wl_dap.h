#pragma once

/*
 * DAP sub-protocol (CMSIS-DAP carried inside WMP), frozen for P5.
 *
 * DAP_DATA payload (TYPE 0x20):
 *   offset 0   session   1B
 *   offset 1   subseq    1B   8-bit serial number, wraps 255 -> 0
 *   offset 2   flags     1B   bit0 FIRST, bit1 LAST, other bits 0
 *   offset 3   ...            opaque CMSIS-DAP packet (<= 64 B in v1)
 *
 * DAP_ACK payload (TYPE 0x21):
 *   offset 0   session   1B
 *   offset 1   ack       1B   cumulative: every subseq up to and including
 *                             this value has been processed (8-bit serial)
 *
 * DAP_CTL payload (TYPE 0x22):
 *   offset 0   action    1B   wl_dap_ctl_t
 *   offset 1   reason    1B   wl_status_t
 *
 * v1 used a stop-and-wait window of depth 1; v2 pipelines up to
 * WL_DAP_WINDOW_DEPTH packets. A retransmit reuses the same session and
 * subseq, so the receiver must not execute the same subseq twice; it answers
 * with the cached response instead (or drops the repeat when there is nothing
 * to resend). Responses are delivered to the host in subseq order.
 *
 * Implementations live in protocol/src/wl_dap.c. This header has no SDK
 * dependency and is shared by the RP2040 firmware, the node firmware and the
 * host unit tests.
 */

#include <stdbool.h>
#include <stdint.h>

#include "wl_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* DAP_DATA field offsets. */
#define WL_DAP_OFF_SESSION 0u
#define WL_DAP_OFF_SUBSEQ 1u
#define WL_DAP_OFF_FLAGS 2u
#define WL_DAP_OFF_PACKET 3u
#define WL_DAP_DATA_HDR_SIZE 3u

/* DAP_ACK field offsets. */
#define WL_DAP_OFF_ACK_SEQ 1u
#define WL_DAP_ACK_SIZE 2u

/* DAP_CTL field offsets. */
#define WL_DAP_OFF_CTL_ACTION 0u
#define WL_DAP_OFF_CTL_REASON 1u
#define WL_DAP_CTL_SIZE 2u

/* DAP_DATA flags. v1 never fragments, so both bits are always set by senders
 * that do not care; receivers ignore them unless fragmentation arrives. */
#define WL_DAP_FLAG_FIRST 0x01u
#define WL_DAP_FLAG_LAST 0x02u

/* CMSIS-DAP v2 packet size reported in ID_DAP_Info. A full-speed bulk
 * endpoint carries this as several 64 B USB packets; the larger packet keeps
 * block transfers at ~63 words instead of 15. */
#define WL_DAP_PACKET_MAX 256u
#define WL_DAP_DATA_MAX (WL_DAP_DATA_HDR_SIZE + WL_DAP_PACKET_MAX)

/* Session number 0 is reserved as "none"; RP2040 picks 1..255 per session. */
#define WL_DAP_SESSION_NONE 0u

/* Pipelined window (v2). The timeout covers a full air round trip
 * (RP2040 -> bridge -> node -> SWD -> back); ESP-NOW adds tens of ms. */
#define WL_DAP_WINDOW_DEPTH 8u
#define WL_DAP_TIMEOUT_MS 50u
#define WL_DAP_MAX_RETRIES 3u
#define WL_DAP_IDLE_TIMEOUT_MS 30000u

/* DAP_CTL actions. */
typedef enum {
    WL_DAP_CTL_START = 0,
    WL_DAP_CTL_STOP = 1,
    WL_DAP_CTL_START_ACK = 2,
    WL_DAP_CTL_START_FAIL = 3,
    WL_DAP_CTL_STOP_ACK = 4,
} wl_dap_ctl_t;

/* MODE_SET / MODE_ACK payload values (TYPE 0x14). */
typedef enum {
    WL_MODE_NORMAL = 0,
    WL_MODE_PAUSE = 1,
    WL_MODE_DAP = 2,
} wl_mode_t;

/* Advance an 8-bit serial number, wrapping 255 -> 0. */
uint8_t wl_dap_seq_next(uint8_t seq);

/* Serial-number comparison: true when a lies after b (distance 1..127).
 * This is the ordering used for subseq dedupe and cumulative ACK checks;
 * equal values and a full wrap (distance 128) are not "after". */
bool wl_dap_seq_after(uint8_t a, uint8_t b);

#ifdef __cplusplus
}
#endif
