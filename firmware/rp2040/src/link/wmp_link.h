#ifndef WL_WMP_LINK_H
#define WL_WMP_LINK_H

/*
 * WMP link to the wireless module: framing, handshake, heartbeat supervision
 * and message routing between the USB side and the UART transport.
 *
 * P3 scope: channel <-> node mapping, SERIAL_DOWN/SERIAL_UP routing, node
 * state and per-channel drop counters. DAP arrives in P5.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl_wmp.h"

/* Snapshot for the configuration port's CH_STATUS_RPT. */
typedef struct {
    uint8_t channel;
    uint8_t state; /* wl_cfg_ch_state_t: 0 unbound, 1 online, 2 offline */
    uint8_t node_id;
    uint8_t addr_len;
    uint8_t addr[WL_PHYS_ADDR_MAX];
    int8_t rssi;
    uint16_t drops;
} wl_ch_status_t;

void wmp_link_init(void);

/* Periodic work: HELLO retries, heartbeat deadline, TX queue. */
void wmp_link_poll(void);

/* Byte sink for wmp_uart; feeds the WMP parser and dispatches frames. */
void wmp_link_rx_bytes(const uint8_t *data, size_t len);

bool wmp_link_is_up(void);

/* Capabilities from the module's HELLO; valid once wmp_link_is_up(). */
const wl_hello_t *wmp_link_peer_caps(void);
uint16_t wmp_link_max_payload(void);

uint8_t wmp_link_bound_count(void);
uint8_t wmp_link_online_count(void);

/* Channel table queries (channel 1..5). */
bool wmp_link_ch_status(uint8_t channel, wl_ch_status_t *out);
bool wmp_link_channel_online(uint8_t channel);
uint8_t wmp_link_channel_of_node(uint8_t node_id);
void wmp_link_ch_add_drops(uint8_t channel, uint16_t n);

/*
 * Queue one SERIAL_DOWN frame. The payload is capped to min(max_payload, 512)
 * and to the per-frame queue slot. Returns the number of bytes accepted, which
 * may be less than len when the TX queue is full.
 */
size_t wmp_link_send_serial(uint8_t node_id, const uint8_t *data, size_t len);

/* Queue one arbitrary end-to-end frame to a node (DAP_DATA / DAP_ACK /
 * DAP_CTL). Returns false when the link is down, the length exceeds the
 * negotiated payload, or the TX queue is full. */
bool wmp_link_send_frame(uint8_t type, uint8_t node_id, const uint8_t *payload,
                         uint16_t len);

bool wmp_link_send_discover(uint16_t duration_ms);bool wmp_link_send_bind(uint8_t channel, const uint8_t *addr, uint8_t addr_len,
                        uint8_t flags);
bool wmp_link_send_unbind(uint8_t channel);

/* Ask the module to restore every persisted binding (called after HELLO). */
void wmp_link_restore_start(void);
bool wmp_link_restoring(void);

/* A manual BIND/UNBIND takes over: stop the restore sequence. */
void wmp_link_restore_cancel(void);

#endif
