#include "net/pair.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "radio/crypto.h"
#include "radio/radio.h"
#include "net/route.h"
#include "link/wmp.h"
#include "wl_types.h"

#define TAG "pair"

/* Keep the whole handshake below the RP2040's 2 s configuration timeout. */
#define PAIR_ACK_TIMEOUT_MS 1200u
#define PAIR_HEARTBEAT_TIMEOUT_MS 700u

typedef enum {
    PAIR_IDLE = 0,
    PAIR_ASSIGN_SENT,
    PAIR_WAIT_HEARTBEAT,
    PAIR_RESTORE_WAIT, /* restore=1: encrypted peer added, waiting for its HB */
} pair_state_t;

static struct {
    pair_state_t state;
    uint8_t channel;
    uint8_t mac[6];
    uint32_t deadline_ms;
} s_pending;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void reply_bind(uint8_t status, uint8_t node_id)
{
    uint8_t payload[2] = {status, node_id};
    (void)wmp_send(WL_TYPE_BIND, WL_ADDR_HOST, payload, sizeof(payload));
}

static void reply_unbind(uint8_t status)
{
    uint8_t payload[1] = {status};
    (void)wmp_send(WL_TYPE_UNBIND, WL_ADDR_HOST, payload, sizeof(payload));
}

static void pending_clear(void)
{
    s_pending.state = PAIR_IDLE;
    s_pending.channel = 0;
    memset(s_pending.mac, 0, sizeof(s_pending.mac));
    s_pending.deadline_ms = 0;
}

static void pending_fail(const char *why)
{
    ESP_LOGW(TAG, "bind ch%u failed: %s", (unsigned)s_pending.channel, why);
    (void)radio_del_peer(s_pending.mac);
    reply_bind(WL_ERR_TIMEOUT, 0);
    pending_clear();
}

void pair_init(void)
{
    pending_clear();
}

void pair_bind(uint8_t channel, const uint8_t *addr, uint8_t addr_len,
               uint8_t flags)
{
    if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX || addr == NULL ||
        addr_len != 6) {
        reply_bind(WL_ERR_LEN, 0);
        return;
    }
    if (s_pending.state != PAIR_IDLE) {
        reply_bind(WL_ERR_STATE, 0);
        return;
    }

    /* One MAC may only serve one channel. */
    wl_bridge_node_t *by_mac = route_by_mac(addr);
    if (by_mac != NULL && by_mac->node_id != channel) {
        ESP_LOGW(TAG, "MAC already bound to ch%u", (unsigned)by_mac->node_id);
        reply_bind(WL_ERR_STATE, 0);
        return;
    }
    /* Rebinding this channel to a different node: drop the old peer. */
    wl_bridge_node_t *old = route_by_node(channel);
    if (old != NULL && memcmp(old->mac, addr, 6) != 0) {
        route_remove(channel);
    }

    uint8_t lmk[16];
    crypto_lmk(addr, lmk);

    if ((flags & WL_BIND_FLAG_RESTORE) != 0) {
        /* Host rebooted: the node keeps its encrypted peer, so add ours and
         * confirm over an encrypted heartbeat instead of re-pairing. */
        if (radio_add_peer(addr, lmk, true) != 0) {
            reply_bind(WL_ERR, 0);
            return;
        }
        uint8_t frame[WL_AIR_MAX_FRAME];
        uint8_t hb[WL_AIR_HEARTBEAT_LEN] = {0, 0, 0x7F, 0};
        size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_HEARTBEAT, hb,
                                 sizeof(hb));
        if (n == 0 || radio_send(addr, frame, n) != 0) {
            (void)radio_del_peer(addr);
            reply_bind(WL_ERR, 0);
            return;
        }
        s_pending.state = PAIR_RESTORE_WAIT;
        s_pending.channel = channel;
        memcpy(s_pending.mac, addr, 6);
        s_pending.deadline_ms = now_ms() + PAIR_ACK_TIMEOUT_MS;
        ESP_LOGI(TAG, "restore ch%u to %02x:%02x:%02x:%02x:%02x:%02x",
                 (unsigned)channel, addr[0], addr[1], addr[2], addr[3], addr[4],
                 addr[5]);
        return;
    }

    /* The node has no LMK peer yet, so PAIR_ASSIGN goes out unencrypted. */
    if (radio_add_peer(addr, lmk, false) != 0) {
        ESP_LOGE(TAG, "add peer %02x:%02x:%02x:%02x:%02x:%02x failed", addr[0],
                 addr[1], addr[2], addr[3], addr[4], addr[5]);
        reply_bind(WL_ERR, 0);
        return;
    }

    uint8_t payload[WL_AIR_PAIR_ASSIGN_LEN] = {channel, radio_channel(), 0, 0};
    uint8_t frame[WL_AIR_MAX_FRAME];
    size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_PAIR_ASSIGN, payload,
                             sizeof(payload));
    if (n == 0 || radio_send(addr, frame, n) != 0) {
        ESP_LOGE(TAG, "PAIR_ASSIGN send failed (n=%u)", (unsigned)n);
        (void)radio_del_peer(addr);
        reply_bind(WL_ERR, 0);
        return;
    }

    s_pending.state = PAIR_ASSIGN_SENT;
    s_pending.channel = channel;
    memcpy(s_pending.mac, addr, 6);
    s_pending.deadline_ms = now_ms() + PAIR_ACK_TIMEOUT_MS;
    ESP_LOGI(TAG, "PAIR_ASSIGN ch%u sent to %02x:%02x:%02x:%02x:%02x:%02x",
             (unsigned)channel, addr[0], addr[1], addr[2], addr[3], addr[4],
             addr[5]);
}

void pair_unbind(uint8_t channel)
{
    if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX) {
        reply_unbind(WL_ERR_LEN);
        return;
    }

    wl_bridge_node_t *node = route_by_node(channel);
    if (node != NULL) {
        uint8_t frame[WL_AIR_MAX_FRAME];
        size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_PAIR_CLEAR, NULL,
                                 0);
        if (n != 0) {
            /* Deliver PAIR_CLEAR before the peer is deleted: esp_now_send is
             * asynchronous and would fail once the peer is gone. */
            radio_prepare_send();
            (void)radio_send(node->mac, frame, n);
            (void)radio_wait_send(50);
        }
    }
    route_remove(channel);
    ESP_LOGI(TAG, "unbind ch%u", (unsigned)channel);
    reply_unbind(WL_OK);
}

static void on_pair_ack(const uint8_t mac[6], const wl_air_t *air)
{
    if (s_pending.state != PAIR_ASSIGN_SENT) {
        return;
    }
    if (memcmp(mac, s_pending.mac, 6) != 0) {
        return;
    }
    if (air->len < WL_AIR_PAIR_ACK_LEN || air->payload[1] != WL_OK) {
        pending_fail("PAIR_ACK status");
        return;
    }

    uint8_t lmk[16];
    crypto_lmk(mac, lmk);
    if (radio_mod_peer(mac, lmk, true) != 0) {
        pending_fail("mod peer");
        return;
    }

    s_pending.state = PAIR_WAIT_HEARTBEAT;
    s_pending.deadline_ms = now_ms() + PAIR_HEARTBEAT_TIMEOUT_MS;
    ESP_LOGI(TAG, "PAIR_ACK ch%u, switched to encrypted",
             (unsigned)s_pending.channel);
}

static void on_heartbeat(const uint8_t mac[6], uint8_t rssi)
{
    if ((s_pending.state == PAIR_WAIT_HEARTBEAT ||
         s_pending.state == PAIR_RESTORE_WAIT) &&
        memcmp(mac, s_pending.mac, 6) == 0) {
        uint8_t channel = s_pending.channel;
        wl_bridge_node_t *node = route_add(channel, mac, true);
        if (node == NULL) {
            pending_fail("node table full");
            return;
        }
        /* RP2040 must learn the channel -> node mapping before it sees the
         * online event, otherwise it drops the event for an unknown node. */
        reply_bind(WL_OK, channel);
        route_mark_seen(mac, rssi);
        ESP_LOGI(TAG, "ch%u bound, encrypted heartbeat received",
                 (unsigned)channel);
        pending_clear();
        return;
    }

    /* Already-bound node: refresh liveness. */
    route_mark_seen(mac, rssi);
}

void pair_on_air(const wl_air_t *air, const uint8_t mac[6], uint8_t rssi)
{
    if (air == NULL) {
        return;
    }

    switch (air->type) {
    case WL_AIR_PAIR_ACK:
        on_pair_ack(mac, air);
        break;
    case WL_AIR_HEARTBEAT:
        on_heartbeat(mac, rssi);
        break;
    case WL_AIR_PAIR_CLEAR: {
        wl_bridge_node_t *node = route_by_mac(mac);
        if (node != NULL) {
            ESP_LOGI(TAG, "PAIR_CLEAR from node %u", (unsigned)node->node_id);
            route_remove(node->node_id);
        }
        break;
    }
    default:
        break;
    }
}

void pair_poll(void)
{
    if (s_pending.state == PAIR_IDLE) {
        return;
    }
    if ((int32_t)(now_ms() - s_pending.deadline_ms) < 0) {
        return;
    }

    pending_fail(s_pending.state == PAIR_ASSIGN_SENT ? "PAIR_ACK timeout"
                                                     : "heartbeat timeout");
}
