#include "cfg/cfg_port.h"

#include <string.h>

#include "pico/time.h"
#include "tusb.h"
#include "config.h"
#include "link/wmp_link.h"
#include "log/wl_log.h"
#include "wl_protocol.h"

#define CFG_CDC 0

#define CFG_PEND_NONE 0u
#define CFG_PEND_SCAN 1u
#define CFG_PEND_BIND 2u
#define CFG_PEND_UNBIND 3u

static uint8_t s_buf[WL_CFG_MAX_FRAME];
static size_t s_len;

static uint8_t s_pend_kind;
static uint8_t s_pend_cmd;
static uint8_t s_pend_seq;
static uint32_t s_pend_start_ms;

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

void cfg_port_init(void) {
    s_len = 0;
    s_pend_kind = CFG_PEND_NONE;
}

static void cfg_send(uint8_t cmd, uint8_t seq, const uint8_t *data,
                     uint16_t len) {
    uint8_t frame[WL_CFG_MAX_FRAME];

    if (len > WL_CFG_MAX_PAYLOAD) {
        return;
    }

    frame[0] = WL_CFG_SYNC0;
    frame[1] = WL_CFG_SYNC1;
    frame[2] = cmd;
    frame[3] = seq;
    frame[4] = (uint8_t)((len >> 8) & 0xFFu);
    frame[5] = (uint8_t)(len & 0xFFu);
    if (len != 0 && data != NULL) {
        memcpy(frame + WL_CFG_HEADER_SIZE, data, len);
    }

    uint16_t crc = wl_crc16(frame, (size_t)WL_CFG_HEADER_SIZE + len);
    frame[WL_CFG_HEADER_SIZE + len] = (uint8_t)((crc >> 8) & 0xFFu);
    frame[WL_CFG_HEADER_SIZE + len + 1u] = (uint8_t)(crc & 0xFFu);

    size_t total = (size_t)WL_CFG_HEADER_SIZE + len + WL_CFG_CRC_SIZE;
    if (tud_cdc_n_write(CFG_CDC, frame, (uint32_t)total) == 0) {
        return;
    }
    tud_cdc_n_write_flush(CFG_CDC);
}

static void cfg_ack(uint8_t seq, uint8_t status, uint8_t cmd) {
    uint8_t data[2] = {status, cmd};
    cfg_send(WL_CFG_RSP_ACK, seq, data, sizeof(data));
}

static void cfg_pend_start(uint8_t kind, uint8_t cmd, uint8_t seq) {
    s_pend_kind = kind;
    s_pend_cmd = cmd;
    s_pend_seq = seq;
    s_pend_start_ms = now_ms();
}

static void cfg_pend_clear(void) {
    s_pend_kind = CFG_PEND_NONE;
}

static void cfg_dispatch(uint8_t cmd, uint8_t seq, const uint8_t *data,
                         uint16_t len) {
    WL_LOGD("cfg", "cmd=0x%02X seq=%u len=%u", (unsigned)cmd, (unsigned)seq,
            (unsigned)len);

    switch (cmd) {
    case WL_CFG_CMD_GET_INFO: {
        if (len != 0) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        uint8_t info[WL_CFG_INFO_RSP_LEN] = {
            0x01, 0x00, /* firmware version 1.0 (big-endian) */
            0x01,       /* hardware version */
            0x00,       /* role: host */
            WL_CFG_CHANNEL_COUNT,
            wmp_link_bound_count(),
            wmp_link_online_count(),
            WL_CFG_CHANNEL_COUNT, /* v2: channel count */
            0x00, /* DAP state: idle */
            0x00, /* DAP channel: none */
        };
        cfg_send(WL_CFG_RSP_INFO, seq, info, sizeof(info));
        break;
    }
    case WL_CFG_CMD_SCAN_START: {
        if (len != 2) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        if (!wmp_link_is_up()) {
            cfg_ack(seq, WL_CFG_ACK_NOT_ALLOWED, cmd);
            return;
        }
        if (s_pend_kind != CFG_PEND_NONE) {
            cfg_ack(seq, WL_CFG_ACK_NOT_ALLOWED, cmd);
            return;
        }
        uint16_t duration = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
        if (!wmp_link_send_discover(duration)) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        cfg_pend_start(CFG_PEND_SCAN, cmd, seq);
        break;
    }
    case WL_CFG_CMD_BIND: {
        if (len < 2 || len > 1u + WL_PHYS_ADDR_MAX) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        uint8_t channel = data[0];
        if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        if (!wmp_link_is_up()) {
            cfg_ack(seq, WL_CFG_ACK_NOT_ALLOWED, cmd);
            return;
        }
        if (s_pend_kind != CFG_PEND_NONE) {
            cfg_ack(seq, WL_CFG_ACK_NOT_ALLOWED, cmd);
            return;
        }
        if (!wmp_link_send_bind(channel, data + 1, (uint8_t)(len - 1u))) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        cfg_pend_start(CFG_PEND_BIND, cmd, seq);
        break;
    }
    case WL_CFG_CMD_UNBIND: {
        if (len != 1) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        uint8_t channel = data[0];
        if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        if (!wmp_link_is_up()) {
            cfg_ack(seq, WL_CFG_ACK_NOT_ALLOWED, cmd);
            return;
        }
        if (s_pend_kind != CFG_PEND_NONE) {
            cfg_ack(seq, WL_CFG_ACK_NOT_ALLOWED, cmd);
            return;
        }
        if (!wmp_link_send_unbind(channel)) {
            cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
            return;
        }
        cfg_pend_start(CFG_PEND_UNBIND, cmd, seq);
        break;
    }
    default:
        WL_LOGW("cfg", "unsupported cmd 0x%02X", (unsigned)cmd);
        cfg_ack(seq, WL_CFG_ACK_FAIL, cmd);
        break;
    }
}

static void cfg_drop_one(void) {
    if (s_len == 0) {
        return;
    }
    memmove(s_buf, s_buf + 1, s_len - 1u);
    s_len -= 1u;
}

static void cfg_process(void) {
    for (;;) {
        size_t sync = 0;
        while (sync + 1u < s_len) {
            if (s_buf[sync] == WL_CFG_SYNC0 &&
                s_buf[sync + 1u] == WL_CFG_SYNC1) {
                break;
            }
            sync++;
        }

        if (sync + 1u >= s_len) {
            if (s_len > 0 && s_buf[s_len - 1] == WL_CFG_SYNC0) {
                if (sync > 0) {
                    s_buf[0] = s_buf[s_len - 1];
                }
                s_len = 1;
            } else {
                s_len = 0;
            }
            return;
        }

        if (sync > 0) {
            memmove(s_buf, s_buf + sync, s_len - sync);
            s_len -= sync;
        }

        if (s_len < WL_CFG_HEADER_SIZE) {
            return;
        }

        uint16_t data_len = (uint16_t)(((uint16_t)s_buf[4] << 8) | s_buf[5]);
        if (data_len > WL_CFG_MAX_PAYLOAD) {
            cfg_drop_one();
            continue;
        }

        size_t total = (size_t)WL_CFG_HEADER_SIZE + data_len + WL_CFG_CRC_SIZE;
        if (s_len < total) {
            return;
        }

        uint16_t crc =
            wl_crc16(s_buf, (size_t)WL_CFG_HEADER_SIZE + data_len);
        uint16_t wire = (uint16_t)(((uint16_t)s_buf[WL_CFG_HEADER_SIZE +
                                                  data_len]
                                    << 8) |
                                   s_buf[WL_CFG_HEADER_SIZE + data_len + 1u]);
        if (crc != wire) {
            WL_LOGD("cfg", "crc error, drop one byte");
            cfg_drop_one();
            continue;
        }

        cfg_dispatch(s_buf[2], s_buf[3], s_buf + WL_CFG_HEADER_SIZE, data_len);

        memmove(s_buf, s_buf + total, s_len - total);
        s_len -= total;
    }
}

void cfg_port_feed(const uint8_t *data, size_t len) {
    if (data == NULL || len == 0) {
        return;
    }
    if (len > sizeof(s_buf)) {
        data += len - sizeof(s_buf);
        len = sizeof(s_buf);
    }
    if (s_len + len > sizeof(s_buf)) {
        size_t drop = s_len + len - sizeof(s_buf);
        memmove(s_buf, s_buf + drop, s_len - drop);
        s_len -= drop;
    }
    memcpy(s_buf + s_len, data, len);
    s_len += len;
    cfg_process();
}

static bool discover_rpt_is_last(const wl_frame_t *f) {
    if (f->len < 4) {
        return false;
    }
    uint8_t addr_len = f->payload[0];
    if (addr_len == 0 || addr_len > WL_PHYS_ADDR_MAX) {
        return false;
    }
    size_t flags_off = 1u + (size_t)addr_len + 1u; /* addr_len | addr | rssi */
    if (flags_off >= f->len) {
        return false;
    }
    return (f->payload[flags_off] & 0x02u) != 0; /* bit1: last report */
}

void cfg_port_on_wmp_frame(const wl_frame_t *frame) {
    if (frame == NULL || frame->src != WL_ADDR_MODULE) {
        return;
    }

    switch (frame->type) {
    case WL_TYPE_DISCOVER_RPT:
        if (s_pend_kind != CFG_PEND_SCAN) {
            WL_LOGD("cfg", "scan report without pending scan");
            return;
        }
        cfg_send(WL_CFG_RSP_SCAN_RESULT, s_pend_seq, frame->payload, frame->len);
        if (discover_rpt_is_last(frame)) {
            WL_LOGI("cfg", "scan finished");
            cfg_pend_clear();
        }
        break;
    case WL_TYPE_BIND:
        if (s_pend_kind != CFG_PEND_BIND) {
            return;
        }
        cfg_ack(s_pend_seq,
                (frame->len >= 1 && frame->payload[0] == WL_OK)
                    ? WL_CFG_ACK_OK
                    : WL_CFG_ACK_FAIL,
                s_pend_cmd);
        cfg_pend_clear();
        break;
    case WL_TYPE_UNBIND:
        if (s_pend_kind != CFG_PEND_UNBIND) {
            return;
        }
        cfg_ack(s_pend_seq,
                (frame->len >= 1 && frame->payload[0] == WL_OK)
                    ? WL_CFG_ACK_OK
                    : WL_CFG_ACK_FAIL,
                s_pend_cmd);
        cfg_pend_clear();
        break;
    default:
        break;
    }
}

void cfg_port_poll(void) {
    if (s_pend_kind == CFG_PEND_NONE) {
        return;
    }
    if ((uint32_t)(now_ms() - s_pend_start_ms) < WL_CFG_REQ_TIMEOUT_MS) {
        return;
    }

    WL_LOGW("cfg", "cmd 0x%02X timeout", (unsigned)s_pend_cmd);
    cfg_ack(s_pend_seq, WL_CFG_ACK_NOT_ALLOWED, s_pend_cmd);
    cfg_pend_clear();
}
