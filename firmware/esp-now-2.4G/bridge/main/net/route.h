#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WL_BRIDGE_MAX_NODES 5u
#define WL_NODE_OFFLINE_MS 1500u

typedef struct {
    bool used;
    uint8_t node_id; /* 1..5 */
    uint8_t mac[6];
    bool encrypted;
    volatile bool online;
    volatile uint32_t last_seen_ms;
    volatile uint8_t rssi;
} wl_bridge_node_t;

void route_init(void);

wl_bridge_node_t *route_add(uint8_t node_id, const uint8_t mac[6],
                            bool encrypted);
void route_remove(uint8_t node_id);

wl_bridge_node_t *route_by_node(uint8_t node_id);
wl_bridge_node_t *route_by_mac(const uint8_t mac[6]);

/* Any frame from a node refreshes liveness. */
void route_mark_seen(const uint8_t mac[6], uint8_t rssi);

/* WMP frame received over the air: refresh liveness and forward to the host. */
void route_on_wmp(const uint8_t *frame, size_t len, const uint8_t mac[6],
                  uint8_t rssi);

/* Send a complete WMP frame to a node (stop-and-wait). Returns 0 on success. */
int route_send_serial(uint8_t node_id, const void *data, size_t len);

/* Low-latency send for DAP frames: queues the frame without waiting for the
 * transmit callback (the session is stop-and-wait, so one frame is in flight
 * at a time). Returns 0 on success. */
int route_send_dap(uint8_t node_id, const void *data, size_t len);

/* Diagnostics: host queue drops, ESP-NOW send failures. */
void route_stats(uint32_t *host_drop, uint32_t *air_fail);

/* Resend NODE_EVENT(online) for every online node, e.g. after the host
 * re-handshakes and may have lost the last state transition. */
void route_resync_host(void);

/* True while at least one node is online. */
bool route_any_online(void);
