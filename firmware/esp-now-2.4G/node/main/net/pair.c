#include "net/pair.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "radio/crypto.h"
#include "radio/radio.h"
#include "net/link.h"
#include "wl_types.h"

#define TAG "pair"
#define ANNOUNCE_PERIOD_MS 1000u
#define ACK_SEND_TIMEOUT_MS 100u

typedef enum {
    PAIR_UNPAIRED = 0,
    PAIR_SWITCH_PENDING, /* PAIR_ACK sent, waiting to switch to encryption */
    PAIR_PAIRED,
} pair_state_t;

static pair_state_t s_state;
static node_cfg_t s_cfg;
static uint32_t s_last_announce_ms;
static uint32_t s_switch_deadline_ms;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static const uint8_t k_bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void send_announce(void)
{
    uint8_t payload[WL_AIR_ANNOUNCE_LEN] = {
        WL_PROTO_VER, WL_AIR_MODEL_NODE, 0x01, 0x00 /* fw 0.1 */, 0, 0, 0, 0,
    };
    uint8_t frame[WL_AIR_MAX_FRAME];
    size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_ANNOUNCE, payload,
                             sizeof(payload));
    if (n != 0) {
        (void)radio_send(k_bcast, frame, n);
    }
}

void pair_init(bool cfg_valid, const node_cfg_t *cfg)
{
    s_last_announce_ms = 0;

    if (cfg_valid && cfg != NULL && cfg->valid) {
        s_cfg = *cfg;
        /* LMK is derived from this node's own MAC, matching the bridge. */
        uint8_t own_mac[6];
        radio_local_mac(own_mac);
        uint8_t lmk[16];
        crypto_lmk(own_mac, lmk);
        if (radio_add_peer(s_cfg.bridge_mac, lmk, true) != 0) {
            ESP_LOGE(TAG, "restore peer failed, going unpaired");
            s_state = PAIR_UNPAIRED;
            return;
        }
        s_state = PAIR_PAIRED;
        ESP_LOGI(TAG, "restored: node %u, ch %u", (unsigned)s_cfg.node_id,
                 (unsigned)s_cfg.channel);
        return;
    }

    s_state = PAIR_UNPAIRED;
    s_cfg.uart_baud = CONFIG_WL_USER_UART_BAUD;
    s_cfg.uart_fmt = 0;
    ESP_LOGI(TAG, "unpaired, announcing on ch %u",
             (unsigned)radio_channel());
}

static void handle_assign(const uint8_t mac[6], const wl_air_t *air)
{
    if (air->len < WL_AIR_PAIR_ASSIGN_LEN) {
        return;
    }
    uint8_t node_id = air->payload[0];
    uint8_t channel = air->payload[1];
    if (node_id < WL_NODE_ID_MIN || node_id > WL_NODE_ID_MAX || channel < 1 ||
        channel > 11) {
        ESP_LOGW(TAG, "bad PAIR_ASSIGN node %u ch %u", (unsigned)node_id,
                 (unsigned)channel);
        return;
    }

    /* A node remembers the first bridge that assigns it. */
    if (s_state != PAIR_UNPAIRED && memcmp(s_cfg.bridge_mac, mac, 6) != 0) {
        ESP_LOGW(TAG, "PAIR_ASSIGN from unknown bridge ignored");
        return;
    }

    ESP_LOGI(TAG, "PAIR_ASSIGN node %u ch %u", (unsigned)node_id,
             (unsigned)channel);

    if (radio_set_channel(channel) != 0) {
        ESP_LOGE(TAG, "set channel %u failed", (unsigned)channel);
        return;
    }

    node_cfg_t cfg = {0};
    cfg.valid = true;
    cfg.node_id = node_id;
    cfg.channel = channel;
    memcpy(cfg.bridge_mac, mac, 6);
    cfg.uart_baud = s_cfg.uart_baud != 0 ? s_cfg.uart_baud
                                         : CONFIG_WL_USER_UART_BAUD;
    cfg.uart_fmt = s_cfg.uart_fmt;
    node_cfg_save(&cfg);
    s_cfg = cfg;

    /* PAIR_ACK must go out before either side switches to encryption. */
    if (radio_add_peer(mac, NULL, false) != 0) {
        ESP_LOGE(TAG, "add bridge peer failed");
        return;
    }
    uint8_t payload[WL_AIR_PAIR_ACK_LEN] = {node_id, WL_OK};
    uint8_t frame[WL_AIR_MAX_FRAME];
    size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_PAIR_ACK, payload,
                             sizeof(payload));
    if (n == 0 || radio_send(mac, frame, n) != 0) {
        ESP_LOGE(TAG, "PAIR_ACK send failed");
        return;
    }

    /* Do not block here: the receive callback shares the WiFi task with the
     * send callback, so wait for completion in pair_poll() instead. */
    s_switch_deadline_ms = now_ms() + ACK_SEND_TIMEOUT_MS;
    s_state = PAIR_SWITCH_PENDING;
}

static void pair_switch_to_encrypted(void)
{
    uint8_t own_mac[6];
    radio_local_mac(own_mac);
    uint8_t lmk[16];
    crypto_lmk(own_mac, lmk);
    if (radio_mod_peer(s_cfg.bridge_mac, lmk, true) != 0) {
        ESP_LOGE(TAG, "switch to encrypted failed");
        return;
    }

    s_state = PAIR_PAIRED;
    ESP_LOGI(TAG, "paired, encrypted heartbeat starts now");
}

static void handle_clear(void)
{
    if (!s_cfg.valid) {
        return;
    }
    ESP_LOGW(TAG, "PAIR_CLEAR, forgetting bridge");
    (void)radio_del_peer(s_cfg.bridge_mac);
    node_cfg_erase();
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_state = PAIR_UNPAIRED;
    s_last_announce_ms = 0;
}

void pair_on_air(const wl_air_t *air, const uint8_t mac[6], uint8_t rssi)
{
    (void)rssi;
    if (air == NULL) {
        return;
    }
    switch (air->type) {
    case WL_AIR_PAIR_ASSIGN:
        handle_assign(mac, air);
        break;
    case WL_AIR_PAIR_CLEAR:
        handle_clear();
        break;
    case WL_AIR_HEARTBEAT:
        if (pair_is_paired() && memcmp(mac, s_cfg.bridge_mac, 6) == 0) {
            link_mark_bridge(rssi);
        }
        break;
    default:
        break;
    }
}

void pair_poll(void)
{
    if (s_state == PAIR_SWITCH_PENDING) {
        uint32_t now = now_ms();
        if (radio_last_send_done() ||
            (int32_t)(now - s_switch_deadline_ms) >= 0) {
            pair_switch_to_encrypted();
        }
        return;
    }

    if (s_state != PAIR_UNPAIRED) {
        return;
    }
    uint32_t now = now_ms();
    if (s_last_announce_ms != 0 &&
        (uint32_t)(now - s_last_announce_ms) < ANNOUNCE_PERIOD_MS) {
        return;
    }
    s_last_announce_ms = now;
    send_announce();
}

bool pair_is_paired(void)
{
    return s_state == PAIR_PAIRED;
}

uint8_t pair_node_id(void)
{
    return s_cfg.valid ? s_cfg.node_id : 0;
}

uint8_t pair_node_addr(void)
{
    return s_cfg.valid ? WL_ADDR_NODE(s_cfg.node_id) : 0;
}

const uint8_t *pair_bridge_mac(void)
{
    return s_cfg.bridge_mac;
}
