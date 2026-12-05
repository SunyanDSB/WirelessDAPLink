#include "net/link.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "net/pair.h"
#include "radio/radio.h"
#include "uart/user_uart.h"
#include "wl_air.h"
#include "wl_wmp.h"

#define TAG "link"

#define HEARTBEAT_PERIOD_MS 500u
#define BRIDGE_TIMEOUT_MS 3000u
#define STATUS_LOG_MS 5000u

#define MODE_NORMAL 0u
#define MODE_PAUSED 1u
#define MODE_DAP 2u

static wl_parser_t s_parser;
static wl_frame_t s_frame;
static uint8_t s_tx_seq;
static uint32_t s_last_bridge_ms;
static uint32_t s_last_heartbeat_ms;
static uint32_t s_last_status_ms;
static uint8_t s_mode;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void send_mode_ack(uint8_t mode)
{
    uint8_t payload[2] = {mode, 0};
    uint8_t frame[WL_WMP_MAX_FRAME];
    size_t n = wl_frame_encode(frame, sizeof(frame), WL_WMP_VER,
                               WL_TYPE_MODE_SET, pair_node_addr(), WL_ADDR_HOST,
                               s_tx_seq++, payload, sizeof(payload));
    if (n != 0) {
        (void)radio_send(pair_bridge_mac(), frame, n);
    }
}

static void send_heartbeat(void)
{
    uint8_t payload[WL_AIR_HEARTBEAT_LEN] = {
        0,                                  /* state: normal */
        0,                                  /* queue level % */
        (uint8_t)(user_uart_drops() >> 8),  /* drop count, BE */
        (uint8_t)(user_uart_drops() & 0xFF),
    };
    uint8_t frame[WL_AIR_MAX_FRAME];
    size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_HEARTBEAT, payload,
                             sizeof(payload));
    if (n != 0) {
        (void)radio_send(pair_bridge_mac(), frame, n);
    }
}

void link_init(void)
{
    wl_parser_init(&s_parser);
    s_tx_seq = 1;
    s_last_bridge_ms = 0;
    s_last_heartbeat_ms = 0;
    s_last_status_ms = 0;
    s_mode = MODE_NORMAL;
    user_uart_set_paused(false);
}

void link_on_wmp(const uint8_t *data, size_t len, const uint8_t mac[6],
                 uint8_t rssi)
{
    (void)rssi;
    if (!pair_is_paired() || memcmp(mac, pair_bridge_mac(), 6) != 0) {
        return;
    }
    s_last_bridge_ms = now_ms();

    wl_parser_feed(&s_parser, data, len);
    while (wl_parser_next(&s_parser, &s_frame) == 1) {
        switch (s_frame.type) {
        case WL_TYPE_SERIAL_DOWN:
            if (WL_ADDR_NODE_ID(s_frame.dst) == pair_node_id()) {
                user_uart_on_serial(s_frame.payload, s_frame.len);
            }
            break;
        case WL_TYPE_MODE_SET:
            if (s_frame.len >= 1) {
                uint8_t mode = s_frame.payload[0];
                if (mode <= MODE_DAP) {
                    s_mode = mode;
                    user_uart_set_paused(mode != MODE_NORMAL);
                    ESP_LOGI(TAG, "mode -> %u", (unsigned)mode);
                }
                send_mode_ack(mode);
            }
            break;
        default:
            break;
        }
    }
}

void link_poll(void)
{
    uint32_t now = now_ms();

    if (s_last_status_ms == 0 ||
        (uint32_t)(now - s_last_status_ms) >= STATUS_LOG_MS) {
        s_last_status_ms = now;
        ESP_LOGI(TAG,
                 "state %s, bridge %s, drops %u, down %lu, up %lu, tx_fail %lu",
                 pair_is_paired() ? "paired" : "unpaired",
                 link_bridge_online() ? "online" : "offline",
                 (unsigned)user_uart_drops(),
                 (unsigned long)user_uart_down_bytes(),
                 (unsigned long)user_uart_rx_bytes(),
                 (unsigned long)radio_tx_fail_count());
    }

    if (!pair_is_paired()) {
        return;
    }

    if (s_last_heartbeat_ms != 0 &&
        (uint32_t)(now - s_last_heartbeat_ms) < HEARTBEAT_PERIOD_MS) {
        return;
    }
    s_last_heartbeat_ms = now;
    send_heartbeat();
}

void link_mark_bridge(uint8_t rssi)
{
    (void)rssi;
    if (pair_is_paired()) {
        s_last_bridge_ms = now_ms();
    }
}

bool link_bridge_online(void)
{
    if (!pair_is_paired() || s_last_bridge_ms == 0) {
        return false;
    }
    return (uint32_t)(now_ms() - s_last_bridge_ms) < BRIDGE_TIMEOUT_MS;
}

bool link_is_paused(void)
{
    return s_mode != MODE_NORMAL;
}
