#include "net/link.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "dap/dap_cmd.h"
#include "net/pair.h"
#include "radio/radio.h"
#include "uart/user_uart.h"
#include "wl_air.h"
#include "wl_dap.h"
#include "wl_wmp.h"

#define TAG "link"

#define HEARTBEAT_PERIOD_MS 500u
#define BRIDGE_TIMEOUT_MS 3000u
#define STATUS_LOG_MS 5000u

#define MODE_NORMAL 0u
#define MODE_PAUSED 1u
#define MODE_DAP 2u

#define DAP_QUEUE_DEPTH 16u
#define DAP_WINDOW 8u

/* One DAP request handed from the ESP-NOW callback to the DAP worker. */
typedef struct {
    uint8_t session;
    uint8_t subseq;
    uint8_t flags;
    uint16_t len;
    uint8_t data[WL_DAP_PACKET_MAX];
} dap_req_t;

static wl_parser_t s_parser;
static wl_frame_t s_frame;
static uint8_t s_tx_seq;
static uint32_t s_last_bridge_ms;
static uint32_t s_last_heartbeat_ms;
static uint32_t s_last_status_ms;
static uint8_t s_mode;

/* DAP session state shared with the worker (only the worker touches the
 * cache; the callback only enqueues). */
static QueueHandle_t s_dap_q;
static uint8_t s_dap_session;
static bool s_dap_session_valid;
static uint8_t s_dap_expected;
static volatile bool s_dap_reset;
static uint8_t s_dap_tx_seq;

typedef struct {
    bool valid;
    uint8_t subseq;
    uint8_t payload[3 + WL_DAP_PACKET_MAX];
    uint16_t len;
} dap_cache_t;

/* Responses of the last DAP_WINDOW subseqs, for retransmits. */
static dap_cache_t s_dap_cache[DAP_WINDOW];

/* Requests that arrived ahead of their turn. */
static dap_req_t s_dap_pending[DAP_WINDOW];
static bool s_dap_pending_used[DAP_WINDOW];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void send_dap_response(const uint8_t *payload, uint16_t len)
{
    uint8_t frame[WL_WMP_MAX_FRAME];
    size_t n = wl_frame_encode(frame, sizeof(frame), WL_WMP_VER,
                               WL_TYPE_DAP_DATA, pair_node_addr(),
                               WL_ADDR_HOST, s_dap_tx_seq++, payload, len);
    if (n != 0) {
        (void)radio_send(pair_bridge_mac(), frame, n);
    }
}

static void dap_reset_cache(void)
{
    memset(s_dap_cache, 0, sizeof(s_dap_cache));
    memset(s_dap_pending_used, 0, sizeof(s_dap_pending_used));
    s_dap_expected = 0;
}

static dap_cache_t *dap_cache_find(uint8_t subseq)
{
    dap_cache_t *c = &s_dap_cache[subseq % DAP_WINDOW];

    return (c->valid && c->subseq == subseq) ? c : NULL;
}

static int dap_pending_find(uint8_t subseq)
{
    for (int i = 0; i < (int)DAP_WINDOW; i++) {
        if (s_dap_pending_used[i] && s_dap_pending[i].subseq == subseq) {
            return i;
        }
    }
    return -1;
}

/* True when subseq lies ahead of the next one to execute, inside the window. */
static bool dap_is_ahead(uint8_t subseq)
{
    uint8_t d = (uint8_t)(subseq - s_dap_expected);

    return d > 0 && d < (uint8_t)DAP_WINDOW;
}

static void dap_process(const dap_req_t *req)
{
    uint8_t rsp[DAP_RSP_MAX];
    uint8_t payload[3 + WL_DAP_PACKET_MAX];

    size_t rlen = dap_cmd_execute(req->data, req->len, rsp, sizeof(rsp));
    payload[0] = req->session;
    payload[1] = req->subseq;
    payload[2] = req->flags;
    if (rlen > 0) {
        memcpy(payload + 3, rsp, rlen);
    }
    uint16_t plen = (uint16_t)(3u + rlen);
    if (plen > sizeof(payload)) {
        plen = sizeof(payload);
    }

    dap_cache_t *c = &s_dap_cache[req->subseq % DAP_WINDOW];
    c->valid = true;
    c->subseq = req->subseq;
    c->len = plen;
    memcpy(c->payload, payload, plen);

    send_dap_response(payload, plen);
    s_dap_expected = wl_dap_seq_next(req->subseq);
    ESP_LOGD(TAG, "dap rsp s%u n%u len%u", (unsigned)req->session,
             (unsigned)req->subseq, (unsigned)rlen);
}

/* DAP packets are executed on core1: the SWD engine's dedicated GPIO
 * channels live there, and the ESP-NOW callback must not block. Requests are
 * executed in subseq order; responses are cached so a retransmit never runs
 * the same command twice. */
static void dap_worker(void *arg)
{
    (void)arg;
    dap_req_t req;

    for (;;) {
        if (xQueueReceive(s_dap_q, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (s_dap_reset) {
            dap_cmd_reset();
            s_dap_session_valid = false;
            s_dap_reset = false;
        }

        if (!s_dap_session_valid || req.session != s_dap_session) {
            s_dap_session = req.session;
            s_dap_session_valid = true;
            dap_reset_cache(); /* RP2040 starts every session at subseq 0 */
        }

        dap_cache_t *cached = dap_cache_find(req.subseq);
        if (cached != NULL) {
            /* Retransmit: resend the cached response, never execute twice. */
            send_dap_response(cached->payload, cached->len);
            continue;
        }

        if (req.subseq == s_dap_expected) {
            dap_process(&req);
            /* Drain requests that arrived ahead of their turn. */
            for (;;) {
                int idx = dap_pending_find(s_dap_expected);

                if (idx < 0) {
                    break;
                }
                dap_req_t pend = s_dap_pending[idx];
                s_dap_pending_used[idx] = false;
                dap_process(&pend);
            }
            continue;
        }

        if (dap_is_ahead(req.subseq)) {
            int slot = dap_pending_find(req.subseq);

            if (slot < 0) {
                for (int i = 0; i < (int)DAP_WINDOW; i++) {
                    if (!s_dap_pending_used[i]) {
                        slot = i;
                        break;
                    }
                }
            }
            if (slot >= 0) {
                s_dap_pending[slot] = req;
                s_dap_pending_used[slot] = true;
            }
            continue;
        }

        ESP_LOGW(TAG, "dap drop s%u n%u (expected %u)",
                 (unsigned)req.session, (unsigned)req.subseq,
                 (unsigned)s_dap_expected);
    }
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

    s_dap_q = xQueueCreate(DAP_QUEUE_DEPTH, sizeof(dap_req_t));
    if (s_dap_q != NULL) {
        xTaskCreatePinnedToCore(dap_worker, "dap", 4096, NULL, 12, NULL, 1);
    }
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
                    if (mode == MODE_DAP) {
                        s_dap_reset = true;
                    }
                    ESP_LOGI(TAG, "mode -> %u", (unsigned)mode);
                }
                send_mode_ack(mode);
            }
            break;
        case WL_TYPE_DAP_DATA:
            if (s_frame.len >= 3 &&
                (size_t)(s_frame.len - 3u) <= WL_DAP_PACKET_MAX) {
                dap_req_t req;
                req.session = s_frame.payload[0];
                req.subseq = s_frame.payload[1];
                req.flags = s_frame.payload[2];
                req.len = (uint16_t)(s_frame.len - 3u);
                memcpy(req.data, s_frame.payload + 3, req.len);
                if (s_dap_q == NULL ||
                    xQueueSend(s_dap_q, &req, 0) != pdTRUE) {
                    /* Dropped: the RP2040 retransmits the same subseq. */
                    ESP_LOGW(TAG, "dap queue full");
                } else {
                    ESP_LOGD(TAG, "dap req s%u n%u len%u",
                             (unsigned)req.session, (unsigned)req.subseq,
                             (unsigned)req.len);
                }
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
