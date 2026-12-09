#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl_wmp.h"

/*
 * DAP routing and mode arbitration (P5).
 *
 * The bridge does not parse CMSIS-DAP: DAP_DATA/DAP_ACK frames are forwarded
 * between the RP2040 and the selected node unchanged. Mode arbitration is the
 * bridge's job:
 *
 *   DAP_CTL(START,k) -> MODE_SET(PAUSE) to every online node
 *                    -> after all MODE_ACK: MODE_SET(DAP) to node k
 *                    -> after k's MODE_ACK: DAP_CTL(START_ACK)
 *   DAP_CTL(STOP)    -> MODE_SET(NORMAL) to every online node (always)
 *   node k offline or 2 s timeout -> START_FAIL + MODE_SET(NORMAL) to all
 *
 * While a session is starting or active, SERIAL_DOWN frames from the host are
 * dropped: the 5 nodes must stop receiving serial data during DAP.
 */

void dap_route_init(void);

/* A DAP_* or DAP_CTL frame arrived from the host (UART task). */
void dap_route_on_host(const wl_frame_t *f);

/* A MODE_SET/MODE_ACK frame arrived from a node. Returns true when consumed
 * (the bridge owns MODE_ACK and does not forward it to the host). */
bool dap_route_on_mode_ack(uint8_t src, const uint8_t *payload, uint16_t len);

/* Node went offline: end an active session on it and report to the host. */
void dap_route_node_offline(uint8_t node_id);

/* Advance the arbitration state machine (called from the WMP task). */
void dap_route_tick(void);

/* True while serial traffic from the host must be held back. */
bool dap_route_serial_blocked(void);

/* True while a DAP session is running against this node (its traffic proves
 * the node is alive even if heartbeats are delayed by the burst). */
bool dap_route_node_active(uint8_t node_id);
