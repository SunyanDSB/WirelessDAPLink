#ifndef WL_WMP_LINK_H
#define WL_WMP_LINK_H

/*
 * WMP link to the wireless module: framing, handshake, heartbeat supervision
 * and message routing between the USB side and the UART transport.
 *
 * P2 scope: HELLO/HEARTBEAT, DISCOVER/BIND/UNBIND forwarding and SERIAL_UP ->
 * channel routing. DAP and multi-node scheduling arrive in later phases.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl_wmp.h"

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

/*
 * Queue one SERIAL_DOWN frame. The payload is capped to min(max_payload, 512)
 * and to the per-frame queue slot. Returns the number of bytes accepted, which
 * may be less than len when the TX queue is full.
 */
size_t wmp_link_send_serial(uint8_t node_id, const uint8_t *data, size_t len);

bool wmp_link_send_discover(uint16_t duration_ms);
bool wmp_link_send_bind(uint8_t channel, const uint8_t *addr, uint8_t addr_len);
bool wmp_link_send_unbind(uint8_t channel);

#endif
