#include "link/wmp_link.h"

#include <string.h>

#include "lwrb/lwrb.h"
#include "pico/time.h"

#include "cfg/cfg_port.h"
#include "config.h"
#include "dap/dap_session.h"
#include "link/wmp_uart.h"
#include "log/wl_log.h"
#include "store/bind_store.h"
#include "usb/cdc_ports.h"
#include "wl_cfg.h"

typedef struct {
    bool bound;
    uint8_t node_id;
    uint8_t addr_len;
    uint8_t addr[WL_PHYS_ADDR_MAX];
    bool online;
    int8_t rssi;
    uint16_t drops;
} channel_t;

static wl_parser_t s_parser;
static wl_frame_t s_rx_frame;
static uint8_t s_frame_buf[WL_WMP_MAX_FRAME];

static bool s_up;
static wl_hello_t s_peer = {
    .proto_ver = WL_PROTO_VER,
    .profile_id = WL_PROFILE_ESPNOW_2G4,
    .max_nodes = WL_NODE_ID_MAX,
    .addr_len = 6,
    .max_payload = WL_WMP_MAX_PAYLOAD,
    .link_timeout_ms = WL_WMP_DEFAULT_LINK_TIMEOUT_MS,
    .status_period_ms = WL_WMP_DEFAULT_STATUS_PERIOD_MS,
    .caps = 0,
};
static uint32_t s_last_rx_ms;
static uint32_t s_last_hello_ms;
static uint32_t s_hello_tries;
static uint16_t s_tx_seq;

static channel_t s_ch[WL_CHANNEL_MAX];
static uint8_t s_pend_bind_ch;
static uint8_t s_pend_unbind_ch;
static bool s_restore_active;
static bool s_restore_have;
static bind_entry_t s_restore_entry;
static uint8_t s_restore_cursor;
static uint8_t s_restore_attempts;
static uint32_t s_restore_retry_ms;

static struct {
    uint16_t len;
    uint8_t data[WL_WMP_MAX_FRAME];
} s_ctrl[WL_WMP_CTRL_DEPTH];
static uint8_t s_ctrl_head;
static uint8_t s_ctrl_count;

static uint8_t s_ser_mem[WL_WMP_SERIAL_QUEUE];
static lwrb_t s_ser;

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

static void restore_step(void);
static void restore_on_rsp(uint8_t status);

static uint16_t link_timeout_ms(void) {
    /* Tolerate one and a half heartbeat periods, and never less than the
     * module's own declared link timeout. Defaults give 1.5 s. */
    uint32_t half_periods = ((uint32_t)s_peer.status_period_ms * 3u) / 2u;
    uint32_t timeout = s_peer.link_timeout_ms;
    if (half_periods > timeout) {
        timeout = half_periods;
    }
    if (timeout < WL_WMP_LINK_TIMEOUT_MIN_MS) {
        timeout = WL_WMP_LINK_TIMEOUT_MIN_MS;
    }
    if (timeout > WL_WMP_LINK_TIMEOUT_MAX_MS) {
        timeout = WL_WMP_LINK_TIMEOUT_MAX_MS;
    }
    return (uint16_t)timeout;
}

static channel_t *channel_at(uint8_t channel) {
    if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX) {
        return NULL;
    }
    return &s_ch[channel - 1u];
}

uint8_t wmp_link_channel_of_node(uint8_t node_id) {
    for (size_t i = 0; i < WL_CHANNEL_MAX; i++) {
        if (s_ch[i].bound && s_ch[i].node_id == node_id) {
            return (uint8_t)(i + 1u);
        }
    }
    return 0;
}

bool wmp_link_channel_online(uint8_t channel) {
    channel_t *ch = channel_at(channel);
    return ch != NULL && ch->bound && ch->online;
}

void wmp_link_ch_add_drops(uint8_t channel, uint16_t n) {
    channel_t *ch = channel_at(channel);
    if (ch == NULL || n == 0) {
        return;
    }
    uint32_t total = (uint32_t)ch->drops + n;
    ch->drops = (uint16_t)(total > 0xFFFFu ? 0xFFFFu : total);
}

bool wmp_link_ch_status(uint8_t channel, wl_ch_status_t *out) {
    channel_t *ch = channel_at(channel);
    if (ch == NULL || out == NULL) {
        return false;
    }
    out->channel = channel;
    out->state = ch->bound ? (ch->online ? WL_CFG_CH_ONLINE : WL_CFG_CH_OFFLINE)
                           : WL_CFG_CH_UNBOUND;
    out->node_id = ch->node_id;
    out->addr_len = ch->addr_len;
    memset(out->addr, 0, sizeof(out->addr));
    if (ch->addr_len != 0) {
        memcpy(out->addr, ch->addr, ch->addr_len);
    }
    out->rssi = ch->rssi;
    out->drops = ch->drops;
    return true;
}

static bool ctrl_push(uint8_t type, uint8_t dst, const void *payload,
                      uint16_t len) {
    if (s_ctrl_count >= WL_WMP_CTRL_DEPTH) {
        return false;
    }
    size_t n = wl_frame_encode(s_frame_buf, sizeof(s_frame_buf), WL_WMP_VER,
                               type, WL_ADDR_HOST, dst, s_tx_seq, payload, len);
    if (n == 0) {
        return false;
    }
    uint8_t slot = (uint8_t)((s_ctrl_head + s_ctrl_count) % WL_WMP_CTRL_DEPTH);
    memcpy(s_ctrl[slot].data, s_frame_buf, n);
    s_ctrl[slot].len = (uint16_t)n;
    s_ctrl_count++;
    s_tx_seq++;
    return true;
}

static bool hello_send(void) {
    /* The host HELLO reuses the 14-byte layout. profile_id and addr_len are 0:
     * the module's own capabilities come from its HELLO, not from this frame. */
    wl_hello_t hello = {
        .proto_ver = WL_PROTO_VER,
        .profile_id = 0,
        .max_nodes = WL_NODE_ID_MAX,
        .addr_len = 0,
        .max_payload = WL_WMP_MAX_PAYLOAD,
        .link_timeout_ms = WL_WMP_DEFAULT_LINK_TIMEOUT_MS,
        .status_period_ms = WL_WMP_DEFAULT_STATUS_PERIOD_MS,
        .caps = 0,
    };
    uint8_t payload[WL_HELLO_SIZE];
    if (wl_hello_encode(payload, sizeof(payload), &hello) == 0) {
        return false;
    }
    return ctrl_push(WL_TYPE_HELLO, WL_ADDR_MODULE, payload, sizeof(payload));
}

static void tx_pump(void) {
    while (s_ctrl_count > 0) {
        uint16_t len = s_ctrl[s_ctrl_head].len;
        if (wmp_uart_free() < len) {
            break;
        }
        if (wmp_uart_write(s_ctrl[s_ctrl_head].data, len) != len) {
            break;
        }
        s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % WL_WMP_CTRL_DEPTH);
        s_ctrl_count--;
    }

    while (lwrb_get_full(&s_ser) >= 2u) {
        uint8_t prefix[2];
        lwrb_peek(&s_ser, 0, prefix, 2);
        uint16_t len = (uint16_t)((uint16_t)prefix[0] | ((uint16_t)prefix[1] << 8));
        if (len == 0 || len > WL_WMP_MAX_FRAME) {
            lwrb_skip(&s_ser, 2); /* cannot happen; drop a corrupt slot */
            continue;
        }
        if (lwrb_get_full(&s_ser) < (lwrb_sz_t)len + 2u) {
            break;
        }
        if (wmp_uart_free() < len) {
            break;
        }
        lwrb_peek(&s_ser, 2, s_frame_buf, len);
        if (wmp_uart_write(s_frame_buf, len) != len) {
            break;
        }
        lwrb_skip(&s_ser, (lwrb_sz_t)len + 2u);
    }
}

static void on_hello(const wl_frame_t *f) {
    wl_hello_t hello;
    if (wl_hello_decode(f->payload, f->len, &hello) != 0) {
        WL_LOGW("link", "short HELLO: len %u", (unsigned)f->len);
        return;
    }
    if (hello.proto_ver != WL_PROTO_VER) {
        WL_LOGW("link", "HELLO version %u, expected %u",
                (unsigned)hello.proto_ver, (unsigned)WL_PROTO_VER);
        return;
    }

    if (hello.max_payload == 0 || hello.max_payload > WL_WMP_MAX_PAYLOAD) {
        hello.max_payload = WL_WMP_MAX_PAYLOAD;
    }
    if (hello.status_period_ms == 0) {
        hello.status_period_ms = WL_WMP_DEFAULT_STATUS_PERIOD_MS;
    }
    if (hello.link_timeout_ms == 0) {
        hello.link_timeout_ms = WL_WMP_DEFAULT_LINK_TIMEOUT_MS;
    }

    bool was_up = s_up;
    s_peer = hello;
    s_up = true;
    s_hello_tries = 0;

    if (!was_up) {
        WL_LOGI("link",
                "module up: profile %u, nodes %u, addr_len %u, payload %u, "
                "timeout %u ms, period %u ms, caps 0x%04lX",
                (unsigned)hello.profile_id, (unsigned)hello.max_nodes,
                (unsigned)hello.addr_len, (unsigned)hello.max_payload,
                (unsigned)hello.link_timeout_ms,
                (unsigned)hello.status_period_ms,
                (unsigned long)hello.caps);
        (void)hello_send();
        wmp_link_restore_start();
    }
}

static void on_bind_rsp(const wl_frame_t *f) {
    if (f->src != WL_ADDR_MODULE || f->len < 2) {
        return;
    }
    uint8_t status = f->payload[0];
    uint8_t node = f->payload[1];

    if (s_pend_bind_ch == 0) {
        return;
    }
    channel_t *ch = channel_at(s_pend_bind_ch);

    if (status == WL_OK && node >= WL_NODE_ID_MIN && node <= WL_NODE_ID_MAX &&
        ch != NULL) {
        ch->bound = true;
        ch->node_id = node;
        ch->online = false;
        WL_LOGI("link", "ch%u bound to node %u", (unsigned)s_pend_bind_ch,
                (unsigned)node);
        cfg_port_notify_channel(s_pend_bind_ch);
    } else {
        WL_LOGW("link", "bind ch%u failed: status %u", (unsigned)s_pend_bind_ch,
                (unsigned)status);
    }
    s_pend_bind_ch = 0;
    if (s_restore_active) {
        restore_on_rsp(status);
    }
}

static void on_unbind_rsp(const wl_frame_t *f) {
    if (f->src != WL_ADDR_MODULE || f->len < 1) {
        return;
    }
    uint8_t status = f->payload[0];

    if (s_pend_unbind_ch == 0) {
        return;
    }
    if (status == WL_OK) {
        channel_t *ch = channel_at(s_pend_unbind_ch);
        if (ch != NULL) {
            memset(ch, 0, sizeof(*ch));
        }
        WL_LOGI("link", "ch%u unbound", (unsigned)s_pend_unbind_ch);
        cfg_port_notify_channel(s_pend_unbind_ch);
    } else {
        WL_LOGW("link", "unbind ch%u failed: status %u",
                (unsigned)s_pend_unbind_ch, (unsigned)status);
    }
    s_pend_unbind_ch = 0;
}

static void on_node_event(const wl_frame_t *f) {
    if (f->len < 3) {
        return;
    }
    uint8_t node = f->payload[0];
    uint8_t event = f->payload[1];
    int rssi = (int)(int8_t)f->payload[2];

    if (node < WL_NODE_ID_MIN || node > WL_NODE_ID_MAX) {
        return;
    }
    uint8_t channel = wmp_link_channel_of_node(node);
    if (channel == 0) {
        return;
    }
    channel_t *ch = channel_at(channel);
    if (ch == NULL) {
        return;
    }

    ch->rssi = (int8_t)rssi;
    if (event == 0 || event == 1) {
        bool online = (event == 1);
        if (ch->online != online) {
            WL_LOGI("link", "ch%u node %u %s, rssi %d", (unsigned)channel,
                    (unsigned)node, online ? "online" : "offline", rssi);
            ch->online = online;
            cfg_port_notify_channel(channel);
        }
    } else {
        WL_LOGD("link", "ch%u node %u update, rssi %d", (unsigned)channel,
                (unsigned)node, rssi);
    }
}

static void route_serial_up(const wl_frame_t *f) {
    uint8_t node = WL_ADDR_NODE_ID(f->src);
    uint8_t channel = wmp_link_channel_of_node(node);
    if (channel == 0 || f->len == 0) {
        return;
    }
    if (dap_session_blocks_serial()) {
        wmp_link_ch_add_drops(channel, (uint16_t)f->len);
        return;
    }
    size_t written = cdc_ports_channel_write((size_t)(channel - 1u), f->payload,
                                             f->len);
    if (written < f->len) {
        wmp_link_ch_add_drops(channel, (uint16_t)(f->len - written));
        WL_LOGD("link", "ch%u uplink full, dropped %u", (unsigned)channel,
                (unsigned)(f->len - written));
    }
}

static void on_frame(const wl_frame_t *f) {
    if (f->ver != WL_WMP_VER) {
        WL_LOGD("link", "drop frame ver %u type 0x%02X", (unsigned)f->ver,
                (unsigned)f->type);
        return;
    }

    s_last_rx_ms = now_ms();

    switch (f->type) {
    case WL_TYPE_HELLO:
        on_hello(f);
        break;
    case WL_TYPE_HEARTBEAT:
        break; /* liveness was refreshed above */
    case WL_TYPE_DISCOVER_RPT:
        cfg_port_on_wmp_frame(f);
        break;
    case WL_TYPE_BIND:
        on_bind_rsp(f);
        cfg_port_on_wmp_frame(f);
        break;
    case WL_TYPE_UNBIND:
        on_unbind_rsp(f);
        cfg_port_on_wmp_frame(f);
        break;
    case WL_TYPE_SERIAL_UP:
        route_serial_up(f);
        break;
    case WL_TYPE_NODE_EVENT:
        on_node_event(f);
        break;
    case WL_TYPE_DAP_DATA:
    case WL_TYPE_DAP_ACK:
    case WL_TYPE_DAP_CTL:
        dap_session_on_wmp(f);
        break;
    case WL_TYPE_LOG:
        WL_LOGD("mod", "%.*s", (int)f->len, (const char *)f->payload);
        break;
    default:
        WL_LOGD("link", "unhandled type 0x%02X len %u", (unsigned)f->type,
                (unsigned)f->len);
        break;
    }
}

void wmp_link_rx_bytes(const uint8_t *data, size_t len) {
    if (data == NULL || len == 0) {
        return;
    }
    wl_parser_feed(&s_parser, data, len);
    while (wl_parser_next(&s_parser, &s_rx_frame) == 1) {
        on_frame(&s_rx_frame);
    }
}

void wmp_link_init(void) {
    wl_parser_init(&s_parser);
    (void)lwrb_init(&s_ser, s_ser_mem, sizeof(s_ser_mem));

    s_up = false;
    s_last_rx_ms = 0;
    s_last_hello_ms = now_ms() - WL_WMP_HELLO_FAST_MS;
    s_hello_tries = 0;
    s_tx_seq = 1;
    s_ctrl_head = 0;
    s_ctrl_count = 0;
    s_pend_bind_ch = 0;
    s_pend_unbind_ch = 0;
    memset(s_ch, 0, sizeof(s_ch));
}

void wmp_link_poll(void) {
    uint32_t now = now_ms();

    if (!s_up) {
        uint32_t interval = (s_hello_tries < WL_WMP_HELLO_FAST_TRIES)
                                ? WL_WMP_HELLO_FAST_MS
                                : WL_WMP_HELLO_SLOW_MS;
        if ((uint32_t)(now - s_last_hello_ms) >= interval) {
            if (hello_send()) {
                s_last_hello_ms = now;
                if (s_hello_tries < 255u) {
                    s_hello_tries++;
                }
            }
        }
    } else if ((uint32_t)(now - s_last_rx_ms) > link_timeout_ms()) {
        s_up = false;
        s_restore_active = false;
        s_hello_tries = 0;
        s_last_hello_ms = now;
        for (size_t i = 0; i < WL_CHANNEL_MAX; i++) {
            if (s_ch[i].bound && s_ch[i].online) {
                s_ch[i].online = false;
                cfg_port_notify_channel((uint8_t)(i + 1u));
            }
        }
        WL_LOGW("link", "module lost: no frame for %u ms",
                (unsigned)link_timeout_ms());
    }

    tx_pump();

    if (s_restore_active) {
        restore_step();
    }
}

bool wmp_link_is_up(void) {
    return s_up;
}

const wl_hello_t *wmp_link_peer_caps(void) {
    return &s_peer;
}

uint16_t wmp_link_max_payload(void) {
    return s_peer.max_payload;
}

uint8_t wmp_link_bound_count(void) {
    uint8_t n = 0;
    for (size_t i = 0; i < WL_CHANNEL_MAX; i++) {
        if (s_ch[i].bound) {
            n++;
        }
    }
    return n;
}

uint8_t wmp_link_online_count(void) {
    uint8_t n = 0;
    for (size_t i = 0; i < WL_CHANNEL_MAX; i++) {
        if (s_ch[i].bound && s_ch[i].online) {
            n++;
        }
    }
    return n;
}

size_t wmp_link_send_serial(uint8_t node_id, const uint8_t *data, size_t len) {
    if (!s_up || data == NULL || len == 0) {
        return 0;
    }
    if (node_id < WL_NODE_ID_MIN || node_id > WL_NODE_ID_MAX) {
        return 0;
    }

    size_t cap = WL_WMP_SERIAL_CHUNK_MAX;
    if (cap > wmp_link_max_payload()) {
        cap = wmp_link_max_payload();
    }
    if (len > cap) {
        len = cap;
    }

    size_t n = wl_frame_encode(s_frame_buf, sizeof(s_frame_buf), WL_WMP_VER,
                               WL_TYPE_SERIAL_DOWN, WL_ADDR_HOST,
                               WL_ADDR_NODE(node_id), s_tx_seq, data,
                               (uint16_t)len);
    if (n == 0) {
        return 0;
    }
    if (lwrb_get_free(&s_ser) < (lwrb_sz_t)n + 2u) {
        return 0;
    }

    uint8_t prefix[2] = {(uint8_t)(n & 0xFFu), (uint8_t)((n >> 8) & 0xFFu)};
    if (lwrb_write(&s_ser, prefix, sizeof(prefix)) != sizeof(prefix)) {
        return 0;
    }
    if (lwrb_write(&s_ser, s_frame_buf, n) != n) {
        return 0;
    }
    s_tx_seq++;
    return len;
}

bool wmp_link_send_frame(uint8_t type, uint8_t node_id, const uint8_t *payload,
                         uint16_t len) {
    if (!s_up || payload == NULL || len == 0) {
        return false;
    }
    if (node_id < WL_NODE_ID_MIN || node_id > WL_NODE_ID_MAX) {
        return false;
    }
    if (len > wmp_link_max_payload()) {
        return false;
    }

    size_t n = wl_frame_encode(s_frame_buf, sizeof(s_frame_buf), WL_WMP_VER,
                               type, WL_ADDR_HOST, WL_ADDR_NODE(node_id),
                               s_tx_seq, payload, len);
    if (n == 0) {
        return false;
    }
    if (lwrb_get_free(&s_ser) < (lwrb_sz_t)n + 2u) {
        return false;
    }

    uint8_t prefix[2] = {(uint8_t)(n & 0xFFu), (uint8_t)((n >> 8) & 0xFFu)};
    if (lwrb_write(&s_ser, prefix, sizeof(prefix)) != sizeof(prefix)) {
        return false;
    }
    if (lwrb_write(&s_ser, s_frame_buf, n) != n) {
        return false;
    }
    s_tx_seq++;
    return true;
}

bool wmp_link_send_discover(uint16_t duration_ms) {
    if (!s_up) {
        return false;
    }
    uint8_t payload[2];
    wl_put_u16le(payload, duration_ms);
    return ctrl_push(WL_TYPE_DISCOVER_REQ, WL_ADDR_MODULE, payload,
                     sizeof(payload));
}

bool wmp_link_send_bind(uint8_t channel, const uint8_t *addr,
                        uint8_t addr_len, uint8_t flags) {
    if (!s_up || channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX ||
        addr == NULL || addr_len == 0 || addr_len > WL_PHYS_ADDR_MAX) {
        return false;
    }

    uint8_t payload[3u + WL_PHYS_ADDR_MAX];
    payload[0] = channel;
    payload[1] = addr_len;
    memcpy(payload + 2, addr, addr_len);
    payload[2u + addr_len] = flags;

    /* Remember the address before the module answers: CH_STATUS_RPT carries
     * the MAC even while the node is offline. */
    channel_t *ch = channel_at(channel);
    if (ch != NULL) {
        memset(ch, 0, sizeof(*ch));
        ch->addr_len = addr_len;
        memcpy(ch->addr, addr, addr_len);
        ch->rssi = (int8_t)0x7F;
    }

    s_pend_bind_ch = channel;
    if (!ctrl_push(WL_TYPE_BIND, WL_ADDR_MODULE, payload,
                   (uint16_t)(3u + addr_len))) {
        WL_LOGW("link", "bind: ctrl queue full");
        if (ch != NULL) {
            memset(ch, 0, sizeof(*ch));
        }
        s_pend_bind_ch = 0;
        return false;
    }
    return true;
}

bool wmp_link_send_unbind(uint8_t channel) {
    if (!s_up || channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX) {
        return false;
    }

    s_pend_unbind_ch = channel;
    if (!ctrl_push(WL_TYPE_UNBIND, WL_ADDR_MODULE, &channel, 1)) {
        s_pend_unbind_ch = 0;
        return false;
    }
    return true;
}

static bool restore_send(void) {
    return wmp_link_send_bind(s_restore_entry.channel, s_restore_entry.addr,
                              s_restore_entry.addr_len, WL_BIND_FLAG_RESTORE);
}

static void restore_step(void) {
    if (!s_restore_active) {
        return;
    }

    if (s_restore_have) {
        if ((int32_t)(now_ms() - s_restore_retry_ms) < 0) {
            return;
        }
        s_restore_attempts++;
        if (s_restore_attempts > 3u) {
            WL_LOGW("link", "restore ch%u timeout, skipped",
                    (unsigned)s_restore_entry.channel);
            s_restore_cursor = s_restore_entry.channel;
            s_restore_have = false;
            s_restore_attempts = 0;
        } else {
            if (restore_send()) {
                WL_LOGI("link", "restore ch%u (node %u)",
                        (unsigned)s_restore_entry.channel,
                        (unsigned)s_restore_entry.node_id);
            }
            s_restore_retry_ms = now_ms() + 1200;
            return;
        }
    }

    uint8_t cursor = s_restore_cursor;
    if (!bind_store_next(&cursor, &s_restore_entry)) {
        s_restore_active = false;
        WL_LOGI("link", "restore finished");
        return;
    }
    s_restore_have = true;
    s_restore_attempts = 0;
    if (restore_send()) {
        WL_LOGI("link", "restore ch%u (node %u)",
                (unsigned)s_restore_entry.channel,
                (unsigned)s_restore_entry.node_id);
    }
    s_restore_retry_ms = now_ms() + 1200;
}

static void restore_on_rsp(uint8_t status) {
    if (!s_restore_active || !s_restore_have) {
        return;
    }
    if (status == WL_OK) {
        s_restore_cursor = s_restore_entry.channel;
        s_restore_have = false;
        s_restore_attempts = 0;
    } else {
        s_restore_attempts++;
        if (s_restore_attempts >= 3u) {
            WL_LOGW("link", "restore ch%u failed, skipped",
                    (unsigned)s_restore_entry.channel);
            s_restore_cursor = s_restore_entry.channel;
            s_restore_have = false;
            s_restore_attempts = 0;
        } else {
            s_restore_retry_ms = now_ms() + 1200;
        }
    }
    restore_step();
}

void wmp_link_restore_cancel(void) {
    s_restore_active = false;
    s_restore_have = false;
}

void wmp_link_restore_start(void) {
    s_restore_active = true;
    s_restore_have = false;
    s_restore_cursor = 0;
    s_restore_attempts = 0;
    restore_step();
}

bool wmp_link_restoring(void) {
    return s_restore_active;
}
