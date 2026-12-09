#include "net/route.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "radio/radio.h"
#include "link/uart_port.h"
#include "wl_air.h"
#include "wl_types.h"
#include "wl_wmp.h"
#include "link/wmp.h"
#include "net/dap_route.h"

#define TAG "route"

#define NODE_QUEUE_FRAMES 24u /* absorb host bursts above the UART drain rate */
#define RR_FRAMES_PER_NODE 8u

static wl_bridge_node_t s_nodes[WL_BRIDGE_MAX_NODES];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_host_drop;
static volatile uint32_t s_air_fail;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void send_node_event(uint8_t node_id, uint8_t event, uint8_t rssi)
{
    uint8_t payload[5] = {node_id, event, rssi, 0, 0};
    (void)wmp_send(WL_TYPE_NODE_EVENT, WL_ADDR_HOST, payload, sizeof(payload));
}

void route_init(void)
{
    memset(s_nodes, 0, sizeof(s_nodes));
}

static void clear_node(uint8_t node_id, bool delete_peer)
{
    wl_bridge_node_t removed = {0};
    bool had = false;

    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < WL_BRIDGE_MAX_NODES; i++) {
        if (s_nodes[i].used && s_nodes[i].node_id == node_id) {
            removed = s_nodes[i];
            memset(&s_nodes[i], 0, sizeof(s_nodes[i]));
            had = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (had) {
        if (delete_peer) {
            (void)radio_del_peer(removed.mac);
        }
        if (removed.online) {
            send_node_event(node_id, 0, 0x7F);
        }
    }
}

wl_bridge_node_t *route_add(uint8_t node_id, const uint8_t mac[6],
                            bool encrypted)
{
    /* Keep the peer that pairing just configured: only drop the table entry. */
    clear_node(node_id, false);

    portENTER_CRITICAL(&s_lock);
    wl_bridge_node_t *slot = NULL;
    for (size_t i = 0; i < WL_BRIDGE_MAX_NODES; i++) {
        if (!s_nodes[i].used) {
            slot = &s_nodes[i];
            break;
        }
    }
    if (slot != NULL) {
        slot->used = true;
        slot->node_id = node_id;
        memcpy(slot->mac, mac, 6);
        slot->encrypted = encrypted;
        slot->online = false;
        slot->last_seen_ms = 0;
        slot->rssi = 0x7F;
    }
    portEXIT_CRITICAL(&s_lock);
    return slot;
}

void route_remove(uint8_t node_id)
{
    clear_node(node_id, true);
}

wl_bridge_node_t *route_by_node(uint8_t node_id)
{
    wl_bridge_node_t *found = NULL;
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < WL_BRIDGE_MAX_NODES; i++) {
        if (s_nodes[i].used && s_nodes[i].node_id == node_id) {
            found = &s_nodes[i];
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}

wl_bridge_node_t *route_by_mac(const uint8_t mac[6])
{
    wl_bridge_node_t *found = NULL;
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < WL_BRIDGE_MAX_NODES; i++) {
        if (s_nodes[i].used && memcmp(s_nodes[i].mac, mac, 6) == 0) {
            found = &s_nodes[i];
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}

static bool mark_seen(const uint8_t mac[6], uint8_t rssi)
{
    bool came_online = false;
    uint8_t node_id = 0;

    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < WL_BRIDGE_MAX_NODES; i++) {
        if (s_nodes[i].used && memcmp(s_nodes[i].mac, mac, 6) == 0) {
            s_nodes[i].last_seen_ms = now_ms();
            s_nodes[i].rssi = rssi;
            if (!s_nodes[i].online) {
                s_nodes[i].online = true;
                came_online = true;
                node_id = s_nodes[i].node_id;
            }
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (came_online) {
        ESP_LOGI(TAG, "node %u online, rssi %d", (unsigned)node_id,
                 (int)(int8_t)rssi);
        send_node_event(node_id, 1, rssi);
    }
    return came_online;
}

void route_mark_seen(const uint8_t mac[6], uint8_t rssi)
{
    (void)mark_seen(mac, rssi);
}

void route_on_wmp(const uint8_t *frame, size_t len, const uint8_t mac[6],
                  uint8_t rssi)
{
    if (frame == NULL || len < WL_WMP_HEADER_SIZE + WL_WMP_CRC_SIZE) {
        return;
    }
    (void)mark_seen(mac, rssi);

    if (frame[3] == WL_TYPE_DAP_DATA || frame[3] == WL_TYPE_DAP_ACK ||
        frame[3] == WL_TYPE_DAP_CTL) {
        ESP_LOGD(TAG, "rx dap type 0x%02x src 0x%02x len %u", frame[3],
                 frame[4], (unsigned)len);
    }

    /* MODE_ACK belongs to the bridge's DAP arbitration; the host never sees
     * it. The frame header was validated by the radio layer. */
    if (frame[3] == WL_TYPE_MODE_SET) {
        uint16_t plen = (uint16_t)(frame[8] | ((uint16_t)frame[9] << 8));
        if (plen <= WL_WMP_MAX_PAYLOAD &&
            len >= (size_t)WL_WMP_HEADER_SIZE + plen + WL_WMP_CRC_SIZE &&
            dap_route_on_mode_ack(frame[4], frame + WL_WMP_HEADER_SIZE,
                                  plen)) {
            return;
        }
    }

    /* Forward the frame unchanged: SRC/DST/TYPE/SEQ stay meaningful for the
     * RP2040, which routes SERIAL_UP by SRC. All host-bound frames go through
     * the TX stream buffer: a direct UART write from the radio callback would
     * interleave with the TX task and corrupt the stream. */
    int rc = uart_port_send(frame, len, 10);
    if (rc != 0) {
        s_host_drop++;
        ESP_LOGW(TAG, "host queue full, dropped %u bytes", (unsigned)len);
    }
}

int route_send_serial(uint8_t node_id, const void *data, size_t len)
{
    wl_bridge_node_t *node = route_by_node(node_id);
    if (node == NULL || !node->online) {
        return -1;
    }
    radio_begin_send();
    radio_prepare_send();
    int rc = radio_send_wait(node->mac, data, len, 50);
    if (rc == 0) {
        (void)radio_wait_send(20);
    } else {
        s_air_fail++;
    }
    radio_end_send();
    return rc;
}

/* One DAP frame in flight: keep the bytes stable until ESP-NOW has copied
 * or sent them, without waiting for the transmit callback. Sized for the
 * largest DAP packet (256 B payload plus WMP framing). */
static uint8_t s_dap_buf[WL_WMP_MAX_FRAME];

int route_send_dap(uint8_t node_id, const void *data, size_t len)
{
    wl_bridge_node_t *node = route_by_node(node_id);
    if (node == NULL || !node->online || data == NULL || len == 0 ||
        len > sizeof(s_dap_buf)) {
        return -1;
    }
    memcpy(s_dap_buf, data, len);
    radio_begin_send();
    int rc = radio_send(node->mac, s_dap_buf, len);
    radio_end_send();
    if (rc != 0) {
        s_air_fail++;
    }
    return rc;
}

void route_stats(uint32_t *host_drop, uint32_t *air_fail){
    if (host_drop != NULL) {
        *host_drop = s_host_drop;
    }
    if (air_fail != NULL) {
        *air_fail = s_air_fail;
    }
}

void route_resync_host(void)
{
    for (uint8_t node_id = WL_NODE_ID_MIN; node_id <= WL_NODE_ID_MAX; node_id++) {
        wl_bridge_node_t *node = route_by_node(node_id);
        if (node != NULL && node->online) {
            send_node_event(node_id, 1, node->rssi);
        }
    }
}

bool route_any_online(void)
{
    bool any = false;
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < WL_BRIDGE_MAX_NODES; i++) {
        if (s_nodes[i].used && s_nodes[i].online) {
            any = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return any;
}
