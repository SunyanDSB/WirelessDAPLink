#include "dap/dap_session.h"

#include <string.h>

#include "pico/time.h"

#include "cfg/cfg_port.h"
#include "link/wmp_link.h"
#include "log/wl_log.h"
#include "usb/dap_winusb.h"
#include "wl_cfg.h"
#include "wl_dap.h"
#include "wl_types.h"

#define START_TIMEOUT_MS 3000u
#define STOP_TIMEOUT_MS 500u
#define IDLE_TIMEOUT_MS 30000u
#define XFER_TIMEOUT_MS 50u
#define XFER_RETRIES 3u

static uint8_t s_state; /* WL_CFG_DAP_* */
static bool s_auto;     /* session started by the DAP endpoint itself */
static uint8_t s_channel;
static uint8_t s_node;
static uint8_t s_session;
static uint32_t s_deadline_ms;

/* One packet in flight (stop-and-wait) plus one queued host packet. */
static bool s_tx_busy;
static uint8_t s_tx_subseq;
static uint8_t s_tx_data[WL_DAP_PACKET_MAX];
static uint16_t s_tx_len;
static uint32_t s_tx_deadline_ms;
static uint8_t s_tx_retries;
static uint8_t s_subseq;

static uint8_t s_q_data[WL_DAP_PACKET_MAX];
static uint16_t s_q_len;
static bool s_q_valid;

/* Response buffer handed to TinyUSB: it must outlive the USB transfer, so the
 * parser's frame buffer cannot be used directly. */
static uint8_t s_rsp[WL_DAP_PACKET_MAX];

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

/* pyOCD talks to the DAP endpoint without a config-port DAP_SELECT: start a
 * session on the first online channel when the first DAP packet arrives. */
static uint8_t first_online_channel(void) {
    for (uint8_t ch = WL_CHANNEL_MIN; ch <= WL_CHANNEL_MAX; ch++) {
        wl_ch_status_t st;
        if (wmp_link_ch_status(ch, &st) && st.state == WL_CFG_CH_ONLINE) {
            return ch;
        }
    }
    return 0;
}

static void notify(uint8_t state, uint8_t reason) {
    cfg_port_notify_dap(state, s_channel, reason);
}

static uint8_t reason_code(uint8_t wl_reason) {
    switch (wl_reason) {
    case WL_OK:
        return WL_CFG_DAP_ERR_NONE;
    case WL_ERR_NOT_FOUND:
        return WL_CFG_DAP_ERR_NODE_OFFLINE;
    case WL_ERR_TIMEOUT:
        return WL_CFG_DAP_ERR_TIMEOUT;
    case WL_ERR_STATE:
        return WL_CFG_DAP_ERR_BUSY;
    default:
        return WL_CFG_DAP_ERR_NODE_REJECT;
    }
}

static bool send_ctl(uint8_t action, uint8_t reason) {
    uint8_t payload[2] = {action, reason};

    return wmp_link_send_frame(WL_TYPE_DAP_CTL, s_node, payload,
                               sizeof(payload));
}

static bool send_data(uint8_t subseq, const uint8_t *pkt, uint16_t len) {
    uint8_t payload[WL_DAP_DATA_MAX];

    if (len > WL_DAP_PACKET_MAX) {
        len = WL_DAP_PACKET_MAX;
    }
    payload[WL_DAP_OFF_SESSION] = s_session;
    payload[WL_DAP_OFF_SUBSEQ] = subseq;
    payload[WL_DAP_OFF_FLAGS] = 0;
    memcpy(payload + WL_DAP_OFF_PACKET, pkt, len);
    return wmp_link_send_frame(WL_TYPE_DAP_DATA, s_node, payload,
                               (uint16_t)(WL_DAP_DATA_HDR_SIZE + len));
}

static void session_end(uint8_t reason) {
    s_state = WL_CFG_DAP_IDLE;
    s_auto = false;
    s_tx_busy = false;
    s_q_valid = false;
    notify(s_state, reason);
}

void dap_session_init(void) {
    s_state = WL_CFG_DAP_IDLE;
    s_channel = 0;
    s_node = 0;
    s_session = 0;
    s_subseq = 0;
    s_tx_busy = false;
    s_q_valid = false;
}

uint8_t dap_session_state(void) {
    return s_state;
}

uint8_t dap_session_channel(void) {
    return s_channel;
}

bool dap_session_blocks_serial(void) {
    return s_state != WL_CFG_DAP_IDLE;
}

uint8_t dap_session_select(uint8_t channel) {
    if (s_state != WL_CFG_DAP_IDLE) {
        /* A session started by the DAP endpoint itself (pyOCD opens the
         * WinUSB interface without DAP_SELECT) is handed over to the config
         * port when it selects the same channel. */
        if (s_auto && channel == s_channel && s_state != WL_CFG_DAP_STOPPING) {
            s_auto = false;
            return WL_CFG_ACK_OK;
        }
        return WL_CFG_ACK_NOT_ALLOWED;
    }
    if (!wmp_link_is_up()) {
        return WL_CFG_ACK_FAIL;
    }

    wl_ch_status_t st;
    if (!wmp_link_ch_status(channel, &st) || st.state != WL_CFG_CH_ONLINE) {
        return WL_CFG_ACK_FAIL;
    }

    s_channel = channel;
    s_node = st.node_id;
    s_session++;
    if (s_session == 0) {
        s_session = 1;
    }
    s_subseq = 0;
    s_tx_busy = false;
    s_q_valid = false;

    if (!send_ctl(WL_DAP_CTL_START, WL_OK)) {
        return WL_CFG_ACK_FAIL;
    }
    s_state = WL_CFG_DAP_STARTING;
    s_deadline_ms = now_ms() + START_TIMEOUT_MS;
    notify(s_state, WL_CFG_DAP_ERR_NONE);
    WL_LOGI("dap", "select ch%u (node %u), session %u", (unsigned)channel,
            (unsigned)s_node, (unsigned)s_session);
    return WL_CFG_ACK_OK;
}

uint8_t dap_session_release(void) {
    if (s_state == WL_CFG_DAP_IDLE) {
        return WL_CFG_ACK_OK;
    }

    (void)send_ctl(WL_DAP_CTL_STOP, WL_OK);
    s_state = WL_CFG_DAP_STOPPING;
    s_deadline_ms = now_ms() + STOP_TIMEOUT_MS;
    s_tx_busy = false;
    s_q_valid = false;
    notify(s_state, WL_CFG_DAP_ERR_NONE);
    WL_LOGI("dap", "release ch%u", (unsigned)s_channel);
    return WL_CFG_ACK_OK;
}

void dap_session_on_usb_packet(const uint8_t *data, uint16_t len) {
    if (data == NULL || len == 0) {
        return;
    }
    if (len > WL_DAP_PACKET_MAX) {
        len = WL_DAP_PACKET_MAX;
    }

    if (s_state == WL_CFG_DAP_IDLE) {
        uint8_t ch = first_online_channel();
        if (ch == 0 || dap_session_select(ch) != WL_CFG_ACK_OK) {
            return;
        }
        s_auto = true;
        WL_LOGI("dap", "auto-select ch%u", (unsigned)ch);
    }

    if (s_state == WL_CFG_DAP_STARTING) {
        /* Hold the first packet until the bridge confirms the session. */
        if (!s_q_valid) {
            memcpy(s_q_data, data, len);
            s_q_len = len;
            s_q_valid = true;
        }
        return;
    }

    if (s_state != WL_CFG_DAP_ACTIVE) {
        return;
    }

    if (s_tx_busy) {
        /* The host is stop-and-wait; keep at most one packet queued. */
        if (!s_q_valid) {
            memcpy(s_q_data, data, len);
            s_q_len = len;
            s_q_valid = true;
        }
        return;
    }

    s_tx_busy = true;
    s_tx_subseq = s_subseq;
    memcpy(s_tx_data, data, len);
    s_tx_len = len;
    s_tx_retries = 0;
    s_tx_deadline_ms = now_ms() + XFER_TIMEOUT_MS;
    (void)send_data(s_tx_subseq, s_tx_data, s_tx_len);
}

void dap_session_on_wmp(const wl_frame_t *f) {
    if (f == NULL) {
        return;
    }

    if (f->type == WL_TYPE_DAP_CTL) {
        if (f->len < 2) {
            return;
        }
        uint8_t action = f->payload[0];
        uint8_t reason = f->payload[1];

        if (action == WL_DAP_CTL_START_ACK) {
            if (s_state == WL_CFG_DAP_STARTING) {
                s_state = WL_CFG_DAP_ACTIVE;
                s_deadline_ms = now_ms() + IDLE_TIMEOUT_MS;
                notify(s_state, WL_CFG_DAP_ERR_NONE);
                WL_LOGI("dap", "active ch%u", (unsigned)s_channel);
                if (s_q_valid) {
                    uint8_t tmp[WL_DAP_PACKET_MAX];
                    uint16_t qlen = s_q_len;

                    memcpy(tmp, s_q_data, qlen);
                    s_q_valid = false;
                    s_tx_busy = true;
                    s_tx_subseq = s_subseq;
                    memcpy(s_tx_data, tmp, qlen);
                    s_tx_len = qlen;
                    s_tx_retries = 0;
                    s_tx_deadline_ms = now_ms() + XFER_TIMEOUT_MS;
                    (void)send_data(s_tx_subseq, s_tx_data, s_tx_len);
                }
            }
        } else if (action == WL_DAP_CTL_START_FAIL) {
            if (s_state == WL_CFG_DAP_STARTING) {
                uint8_t why = reason_code(reason);
                session_end(why);
                WL_LOGW("dap", "start failed, reason %u", (unsigned)why);
            }
        } else if (action == WL_DAP_CTL_STOP_ACK ||
                   action == WL_DAP_CTL_STOP) {
            if (s_state != WL_CFG_DAP_IDLE) {
                uint8_t why = reason_code(reason);
                session_end(why);
                WL_LOGI("dap", "stopped, reason %u", (unsigned)why);
            }
        }
        return;
    }

    if (f->type == WL_TYPE_DAP_DATA) {
        if (s_state != WL_CFG_DAP_ACTIVE || f->len < WL_DAP_DATA_HDR_SIZE) {
            return;
        }
        const uint8_t *p = f->payload;
        if (p[WL_DAP_OFF_SESSION] != s_session) {
            return; /* stale session */
        }
        if (!s_tx_busy || p[WL_DAP_OFF_SUBSEQ] != s_tx_subseq) {
            return; /* duplicate or unsolicited response */
        }

        uint16_t n = (uint16_t)(f->len - WL_DAP_DATA_HDR_SIZE);
        if (n > WL_DAP_PACKET_MAX) {
            n = WL_DAP_PACKET_MAX;
        }
        memcpy(s_rsp, p + WL_DAP_OFF_PACKET, n);
        (void)dap_winusb_write(s_rsp, n);

        s_tx_busy = false;
        s_subseq++;
        s_deadline_ms = now_ms() + IDLE_TIMEOUT_MS;

        if (s_q_valid) {
            uint8_t tmp[WL_DAP_PACKET_MAX];
            uint16_t qlen = s_q_len;

            memcpy(tmp, s_q_data, qlen);
            s_q_valid = false;
            s_tx_busy = true;
            s_tx_subseq = s_subseq;
            memcpy(s_tx_data, tmp, qlen);
            s_tx_len = qlen;
            s_tx_retries = 0;
            s_tx_deadline_ms = now_ms() + XFER_TIMEOUT_MS;
            (void)send_data(s_tx_subseq, s_tx_data, s_tx_len);
        }
        return;
    }

    /* WL_TYPE_DAP_ACK: optional in v1, the response itself acknowledges. */
}

void dap_session_poll(void) {
    uint32_t now = now_ms();

    if (s_state == WL_CFG_DAP_STARTING || s_state == WL_CFG_DAP_STOPPING) {
        if ((int32_t)(now - s_deadline_ms) >= 0) {
            (void)send_ctl(WL_DAP_CTL_STOP, WL_OK);
            session_end(WL_CFG_DAP_ERR_TIMEOUT);
            WL_LOGW("dap", "state %u timeout", (unsigned)s_state);
        }
        return;
    }

    if (s_state != WL_CFG_DAP_ACTIVE) {
        return;
    }

    if ((int32_t)(now - s_deadline_ms) >= 0) {
        (void)send_ctl(WL_DAP_CTL_STOP, WL_OK);
        session_end(WL_CFG_DAP_ERR_TIMEOUT);
        WL_LOGW("dap", "idle timeout, session closed");
        return;
    }

    if (!s_tx_busy || (int32_t)(now - s_tx_deadline_ms) < 0) {
        return;
    }

    if (s_tx_retries >= XFER_RETRIES) {
        (void)send_ctl(WL_DAP_CTL_STOP, WL_ERR_TIMEOUT);
        session_end(WL_CFG_DAP_ERR_TIMEOUT);
        WL_LOGW("dap", "transfer retries exhausted, session closed");
        return;
    }

    s_tx_retries++;
    (void)send_data(s_tx_subseq, s_tx_data, s_tx_len);
    s_tx_deadline_ms = now + XFER_TIMEOUT_MS;
}
