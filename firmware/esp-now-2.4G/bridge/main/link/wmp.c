#include "link/wmp.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "link/uart_port.h"
#include "wl_types.h"

#include "net/discover.h"
#include "net/pair.h"
#include "net/route.h"
#include "net/dap_route.h"

#define TAG "wmp"

#define STATUS_PERIOD_MS 1000u
#define HELLO_PERIOD_MS 1000u
#define SERIAL_CHUNK_MAX 512u
#define SEND_TIMEOUT_MS 10u

static uint16_t s_seq;
static volatile bool s_host_hello;
#if CONFIG_WL_BRIDGE_LOOPBACK
static bool s_bound[WL_NODE_ID_MAX];
#endif

static bool send_frame(uint8_t src, uint8_t type, uint8_t dst,
                       const void *payload, uint16_t len)
{
    uint8_t frame[WL_WMP_MAX_FRAME];
    uint16_t seq = (uint16_t)__atomic_fetch_add(&s_seq, 1u, __ATOMIC_RELAXED);

    size_t n = wl_frame_encode(frame, sizeof(frame), WL_WMP_VER, type, src, dst,
                               seq, payload, len);
    if (n == 0) {
        return false;
    }
    return uart_port_send(frame, n, SEND_TIMEOUT_MS) == 0;
}

bool wmp_send(uint8_t type, uint8_t dst, const void *payload, uint16_t len)
{
    return send_frame(WL_ADDR_MODULE, type, dst, payload, len);
}

static void send_hello(void)
{
    const wl_hello_t hello = {
        .proto_ver = WL_PROTO_VER,
        .profile_id = WL_PROFILE_ESPNOW_2G4,
        .max_nodes = WL_NODE_ID_MAX,
        .addr_len = 6,
        .max_payload = WL_WMP_MAX_PAYLOAD,
        .link_timeout_ms = 1500,
        .status_period_ms = STATUS_PERIOD_MS,
        .caps = WL_CAP_BROADCAST | WL_CAP_ENCRYPT | WL_CAP_RSSI |
                WL_CAP_LINK_EVENT,
    };
    uint8_t payload[WL_HELLO_SIZE];
    if (wl_hello_encode(payload, sizeof(payload), &hello) == 0) {
        return;
    }
    (void)wmp_send(WL_TYPE_HELLO, WL_ADDR_HOST, payload, sizeof(payload));
}

static void send_heartbeat(void)
{
    const uint8_t payload[4] = {
        0,    /* state: normal */
        0,    /* queue water level % (no data path yet) */
        0x7F, /* RSSI invalid */
        0,
    };
    (void)wmp_send(WL_TYPE_HEARTBEAT, WL_ADDR_HOST, payload, sizeof(payload));
}

#if CONFIG_WL_BRIDGE_LOOPBACK
static void send_scan_reports(void)
{
    for (uint8_t node = WL_NODE_ID_MIN; node <= WL_NODE_ID_MAX; node++) {
        uint8_t addr[6] = {0x02, 0x00, 0x00, 0x00, 0x00, node};
        char name[16];
        int name_len = snprintf(name, sizeof(name), "WL-Node%u", (unsigned)node);
        if (name_len < 0) {
            name_len = 0;
        }

        uint8_t payload[1 + 6 + 1 + 1 + 1 + sizeof(name)];
        size_t off = 0;
        payload[off++] = sizeof(addr);
        memcpy(payload + off, addr, sizeof(addr));
        off += sizeof(addr);
        payload[off++] = (uint8_t)(int8_t)(-45 - (int)node); /* RSSI */
        payload[off++] = (uint8_t)((node == WL_NODE_ID_MAX ? 0x02u : 0u) |
                                   (s_bound[node - 1u] ? 0x01u : 0u));
        payload[off++] = (uint8_t)name_len;
        memcpy(payload + off, name, (size_t)name_len);
        off += (size_t)name_len;

        (void)wmp_send(WL_TYPE_DISCOVER_RPT, WL_ADDR_HOST, payload,
                       (uint16_t)off);
    }
}

static void send_node_event(uint8_t node, uint8_t event, uint8_t rssi)
{
    uint8_t payload[5] = {node, event, rssi, 0, 0};
    (void)wmp_send(WL_TYPE_NODE_EVENT, WL_ADDR_HOST, payload, sizeof(payload));
}

static void handle_bind(const wl_frame_t *f)
{
    if (f->len < 2) {
        return;
    }
    uint8_t channel = f->payload[0];
    uint8_t addr_len = f->payload[1];
    if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX || addr_len == 0 ||
        addr_len > WL_PHYS_ADDR_MAX || f->len < (uint16_t)(2u + addr_len)) {
        const uint8_t rsp[2] = {WL_ERR_LEN, 0};
        (void)wmp_send(WL_TYPE_BIND, WL_ADDR_HOST, rsp, sizeof(rsp));
        return;
    }

    s_bound[channel - 1u] = true;
    ESP_LOGI(TAG, "bind ch%u -> fake node %u", (unsigned)channel,
             (unsigned)channel);

    const uint8_t rsp[2] = {WL_OK, channel};
    (void)wmp_send(WL_TYPE_BIND, WL_ADDR_HOST, rsp, sizeof(rsp));
    send_node_event(channel, 1, (uint8_t)(int8_t)-40);
}

static void handle_unbind(const wl_frame_t *f)
{
    if (f->len < 1) {
        return;
    }
    uint8_t channel = f->payload[0];
    if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX) {
        return;
    }

    s_bound[channel - 1u] = false;
    ESP_LOGI(TAG, "unbind ch%u", (unsigned)channel);
    send_node_event(channel, 0, 0x7F);

    const uint8_t rsp[1] = {WL_OK};
    (void)wmp_send(WL_TYPE_UNBIND, WL_ADDR_HOST, rsp, sizeof(rsp));
}

static void handle_serial_down(const wl_frame_t *f)
{
    uint8_t node = WL_ADDR_NODE_ID(f->dst);
    if (node < WL_NODE_ID_MIN || node > WL_NODE_ID_MAX ||
        !s_bound[node - 1u] || f->len == 0) {
        return;
    }
    (void)send_frame(WL_ADDR_NODE(node), WL_TYPE_SERIAL_UP, WL_ADDR_HOST,
                     f->payload, f->len);
}
#endif /* CONFIG_WL_BRIDGE_LOOPBACK */

void wmp_on_frame(const wl_frame_t *f)
{
    if (f->ver != WL_WMP_VER) {
        ESP_LOGD(TAG, "drop frame ver %u", (unsigned)f->ver);
        return;
    }

    if (f->type == WL_TYPE_HELLO) {
        if (!s_host_hello) {
            ESP_LOGI(TAG, "host HELLO received, capabilities negotiated");
        }
        s_host_hello = true;
        send_hello();
        /* The host may have lost channel state while re-handshaking. */
        route_resync_host();
        return;
    }
    if (f->type == WL_TYPE_HEARTBEAT) {
        return;
    }

#if CONFIG_WL_BRIDGE_LOOPBACK
    switch (f->type) {
    case WL_TYPE_DISCOVER_REQ:
        ESP_LOGI(TAG, "scan request, reporting %u fake nodes",
                 (unsigned)WL_NODE_ID_MAX);
        send_scan_reports();
        break;
    case WL_TYPE_BIND:
        handle_bind(f);
        break;
    case WL_TYPE_UNBIND:
        handle_unbind(f);
        break;
    case WL_TYPE_SERIAL_DOWN:
        handle_serial_down(f);
        break;
    default:
        ESP_LOGD(TAG, "type 0x%02X ignored", (unsigned)f->type);
        break;
    }
#else
    switch (f->type) {
    case WL_TYPE_DISCOVER_REQ:
        discover_reply();
        break;
    case WL_TYPE_BIND: {
        ESP_LOGI(TAG, "BIND len=%u ch=%u alen=%u", (unsigned)f->len,
                 (unsigned)(f->len > 0 ? f->payload[0] : 0),
                 (unsigned)(f->len > 1 ? f->payload[1] : 0));
        uint8_t alen = f->len > 1 ? f->payload[1] : 0;
        if (f->len >= 2 && f->payload[0] >= WL_CHANNEL_MIN &&
            f->payload[0] <= WL_CHANNEL_MAX && f->len >= (uint16_t)(2u + alen)) {
            uint8_t flags = f->len >= (uint16_t)(3u + alen)
                                ? f->payload[2u + alen]
                                : 0u;
            pair_bind(f->payload[0], f->payload + 2, alen, flags);
        } else {
            uint8_t rsp[2] = {WL_ERR_LEN, 0};
            (void)wmp_send(WL_TYPE_BIND, WL_ADDR_HOST, rsp, sizeof(rsp));
        }
        break;
    }
    case WL_TYPE_UNBIND:
        if (f->len >= 1) {
            pair_unbind(f->payload[0]);
        } else {
            uint8_t rsp[1] = {WL_ERR_LEN};
            (void)wmp_send(WL_TYPE_UNBIND, WL_ADDR_HOST, rsp, sizeof(rsp));
        }
        break;
    case WL_TYPE_SERIAL_DOWN: {
        if (dap_route_serial_blocked()) {
            /* DAP owns the air for now: the nodes must not receive serial
             * data, and the host already counts these as dropped. */
            ESP_LOGD(TAG, "serial down held during dap");
            break;
        }
        /* Rebuild the full WMP frame: the node expects the same frame format
         * the RP2040 produced, not the bare payload. */
        uint8_t frame[WL_WMP_MAX_FRAME];
        size_t n = wl_frame_encode(frame, sizeof(frame), f->ver, f->type, f->src,
                                   f->dst, f->seq, f->payload, f->len);
        if (n == 0 ||
            route_send_serial(WL_ADDR_NODE_ID(f->dst), frame, n) != 0) {
            ESP_LOGW(TAG, "serial down to node %u dropped",
                     (unsigned)WL_ADDR_NODE_ID(f->dst));
        } else {
            ESP_LOGD(TAG, "down node %u len %u",
                     (unsigned)WL_ADDR_NODE_ID(f->dst), (unsigned)f->len);
        }
        break;
    }
    case WL_TYPE_DAP_DATA:
    case WL_TYPE_DAP_ACK:
    case WL_TYPE_DAP_CTL:
        dap_route_on_host(f);
        break;
    default:
        ESP_LOGD(TAG, "type 0x%02X ignored", (unsigned)f->type);
        break;
    }
#endif
}

static void wmp_task(void *arg)
{
    (void)arg;
    uint32_t last_hello = 0;
    uint32_t last_heartbeat = 0;

    for (;;) {
        uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

        if (!s_host_hello) {
            if (now - last_hello >= HELLO_PERIOD_MS) {
                last_hello = now;
                send_hello();
            }
        } else if (now - last_heartbeat >= STATUS_PERIOD_MS) {
            last_heartbeat = now;
            send_heartbeat();
        }

        dap_route_tick();

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void wmp_init(void)
{
    s_seq = 1;
    s_host_hello = false;
#if CONFIG_WL_BRIDGE_LOOPBACK
    memset(s_bound, 0, sizeof(s_bound));
#endif

    xTaskCreatePinnedToCore(wmp_task, "wmp", 4096, NULL, 5, NULL, 1);
}
