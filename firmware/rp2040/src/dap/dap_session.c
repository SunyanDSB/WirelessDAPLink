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
/* Generous: the node may still be working through a pipelined burst;
 * a premature retry storm closed sessions during flash erase. */
#define XFER_TIMEOUT_MS 200u
#define XFER_RETRIES 5u
/* A host that dies between a request and its response leaves the response
 * queued on IN. The next host would read it as the answer to its own
 * request, so a pending IN this old means reconnect, not a slow read. */
#define STALE_IN_MS 1000u

/* Pipelined window: the host may keep up to WL_DAP_WINDOW_DEPTH packets
 * outstanding; responses are delivered to USB in the order the host sent
 * them, even when the node answers out of order. */
#define DAP_WINDOW WL_DAP_WINDOW_DEPTH
#define DAP_QUEUE DAP_WINDOW

typedef struct {
    bool active; /* sent, response not yet delivered */
    uint8_t subseq;
    uint16_t len;
    uint8_t data[WL_DAP_PACKET_MAX];
    uint32_t deadline_ms;
    uint8_t retries;
    bool has_rsp;
    uint16_t rsp_len;
    uint8_t rsp[WL_DAP_PACKET_MAX];
} dap_slot_t;

static uint8_t s_state; /* WL_CFG_DAP_* */
static bool s_auto;     /* session started by the DAP endpoint itself */
static uint8_t s_channel;
static uint8_t s_node;
static uint8_t s_session;
static uint32_t s_deadline_ms;

static dap_slot_t s_slot[DAP_WINDOW];
static uint8_t s_next_subseq;    /* subseq assigned to the next packet */
static uint8_t s_deliver_subseq; /* next response expected by the host */
static uint8_t s_outstanding;    /* active slots */

/* DAP_CTL carries no session id, so a STOP_ACK that arrives after a new
 * session has already been started belongs to the previous one. Track which
 * START a STOP was sent for and ignore the reply once a newer START went out. */
static uint8_t s_start_gen;
static uint8_t s_stop_gen;

/* Host packets that arrive while the window is full. */
static uint8_t s_q_data[DAP_QUEUE][WL_DAP_PACKET_MAX];
static uint16_t s_q_len[DAP_QUEUE];
static uint8_t s_q_head;
static uint8_t s_q_tail;
static uint8_t s_q_count;

/* The IN transfer's source buffer must stay valid until it completes. */
static uint8_t s_in_rsp[WL_DAP_PACKET_MAX];
static uint16_t s_in_len;
static uint8_t s_in_subseq;
static bool s_in_busy;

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

/* Ask the module to release the target for the session currently running. */
static void request_stop(uint8_t reason) {
    s_stop_gen = s_start_gen;
    (void)send_ctl(WL_DAP_CTL_STOP, reason);
}

static bool send_data(uint8_t subseq, const uint8_t *pkt, uint16_t len) {
    uint8_t payload[WL_DAP_DATA_MAX];

    if (len > WL_DAP_PACKET_MAX) {
        len = WL_DAP_PACKET_MAX;
    }
    payload[WL_DAP_OFF_SESSION] = s_session;
    payload[WL_DAP_OFF_SUBSEQ] = subseq;
    payload[WL_DAP_OFF_FLAGS] = WL_DAP_FLAG_FIRST | WL_DAP_FLAG_LAST;
    memcpy(payload + WL_DAP_OFF_PACKET, pkt, len);
    return wmp_link_send_frame(WL_TYPE_DAP_DATA, s_node, payload,
                               (uint16_t)(WL_DAP_DATA_HDR_SIZE + len));
}

static void queue_clear(void) {
    s_q_head = 0;
    s_q_tail = 0;
    s_q_count = 0;
}

/* Deliver responses to USB strictly in host order. */
static void flush_deliver(void) {
    if (s_in_busy) {
        if (!dap_winusb_tx_ready()) {
            return;
        }
        /* Previous IN transfer completed. */
        dap_slot_t *done = &s_slot[s_in_subseq % DAP_WINDOW];
        if (done->active && done->subseq == s_in_subseq) {
            done->active = false;
            done->has_rsp = false;
            if (s_outstanding > 0) {
                s_outstanding--;
            }
        }
        s_deliver_subseq = wl_dap_seq_next(s_deliver_subseq);
        s_in_busy = false;
    }

    for (;;) {
        dap_slot_t *slot = &s_slot[s_deliver_subseq % DAP_WINDOW];

        if (!slot->active || slot->subseq != s_deliver_subseq || !slot->has_rsp) {
            break;
        }
        if (!dap_winusb_tx_ready()) {
            break;
        }
        memcpy(s_in_rsp, slot->rsp, slot->rsp_len);
        s_in_len = slot->rsp_len;
        s_in_subseq = slot->subseq;
        if (!dap_winusb_write(s_in_rsp, s_in_len)) {
            break;
        }
        s_in_busy = true;
        s_in_subseq = slot->subseq;
        s_deadline_ms = now_ms() + IDLE_TIMEOUT_MS;
        break; /* one IN transfer at a time; poll completes it */
    }
}

static void dispatch_host(void) {
    while (s_q_count > 0 && s_outstanding < DAP_WINDOW) {
        uint8_t subseq = s_next_subseq;
        dap_slot_t *slot = &s_slot[subseq % DAP_WINDOW];
        uint16_t len = s_q_len[s_q_head];

        memset(slot, 0, sizeof(*slot));
        slot->active = true;
        slot->subseq = subseq;
        slot->len = len;
        memcpy(slot->data, s_q_data[s_q_head], len);
        slot->retries = 0;
        slot->deadline_ms = now_ms() + XFER_TIMEOUT_MS;

        if (!send_data(subseq, slot->data, len)) {
            /* Link is down; keep the host packet queued. */
            slot->active = false;
            break;
        }
        s_next_subseq = wl_dap_seq_next(s_next_subseq);
        s_outstanding++;
        s_q_head = (uint8_t)((s_q_head + 1u) % DAP_QUEUE);
        s_q_count--;
        s_deadline_ms = now_ms() + IDLE_TIMEOUT_MS;
    }
}

static void window_clear(void) {
    memset(s_slot, 0, sizeof(s_slot));
    s_next_subseq = 0;
    s_deliver_subseq = 0;
    s_outstanding = 0;
    s_in_busy = false;
    queue_clear();
}

static void session_end(uint8_t reason) {
    s_state = WL_CFG_DAP_IDLE;
    s_auto = false;
    window_clear();
    notify(s_state, reason);
}

/* End a running session and tell the module to release the target. */
static void session_abort(uint8_t reason) {
    if (s_state == WL_CFG_DAP_IDLE) {
        return;
    }
    request_stop(WL_OK);
    session_end(reason);
}

void dap_session_on_host_reset(void) {
    if (s_state == WL_CFG_DAP_IDLE) {
        return;
    }
    session_abort(WL_CFG_DAP_ERR_NONE);
    WL_LOGW("dap", "usb reset, session ch%u closed", (unsigned)s_channel);
}

void dap_session_init(void) {
    s_state = WL_CFG_DAP_IDLE;
    s_channel = 0;
    s_node = 0;
    s_session = 0;
    window_clear();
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
    window_clear();

    if (!send_ctl(WL_DAP_CTL_START, WL_OK)) {
        return WL_CFG_ACK_FAIL;
    }
    s_start_gen++;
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

    request_stop(WL_OK);
    s_state = WL_CFG_DAP_STOPPING;
    s_deadline_ms = now_ms() + STOP_TIMEOUT_MS;
    window_clear();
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

    /* A response nobody read belongs to the previous host: drop it and
     * restart the session before serving the new host. */
    if (dap_winusb_tx_stale(STALE_IN_MS)) {
        WL_LOGW("dap", "stale IN, host reconnected");
        dap_winusb_abort_tx();
        session_abort(WL_CFG_DAP_ERR_NONE);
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
        /* Hold early packets until the bridge confirms the session. */
        if (s_q_count == 0) {
            memcpy(s_q_data[0], data, len);
            s_q_len[0] = len;
            s_q_head = 0;
            s_q_tail = 1 % DAP_QUEUE;
            s_q_count = 1;
        }
        return;
    }

    if (s_state != WL_CFG_DAP_ACTIVE) {
        return;
    }

    if (s_q_count >= DAP_QUEUE) {
        WL_LOGW("dap", "host packet dropped (queue full)");
        return;
    }
    memcpy(s_q_data[s_q_tail], data, len);
    s_q_len[s_q_tail] = len;
    s_q_tail = (uint8_t)((s_q_tail + 1u) % DAP_QUEUE);
    s_q_count++;
    dispatch_host();
    flush_deliver();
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
                dispatch_host();
            }
        } else if (action == WL_DAP_CTL_START_FAIL) {
            if (s_state == WL_CFG_DAP_STARTING) {
                uint8_t why = reason_code(reason);
                session_end(why);
                WL_LOGW("dap", "start failed, reason %u", (unsigned)why);
            }
        } else if (action == WL_DAP_CTL_STOP_ACK) {
            /* Reply to our own STOP. A newer START may already have gone out
             * (host reconnect); its session must survive this late answer. */
            if (s_state != WL_CFG_DAP_IDLE && s_start_gen == s_stop_gen) {
                uint8_t why = reason_code(reason);
                session_end(why);
                WL_LOGI("dap", "stopped, reason %u", (unsigned)why);
            } else if (s_state != WL_CFG_DAP_IDLE) {
                WL_LOGD("dap", "stale stop ack ignored");
            }
        } else if (action == WL_DAP_CTL_STOP) {
            /* The module ended the session (node offline, takeover). */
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

        uint8_t subseq = p[WL_DAP_OFF_SUBSEQ];
        dap_slot_t *slot = &s_slot[subseq % DAP_WINDOW];
        if (!slot->active || slot->subseq != subseq) {
            WL_LOGW("dap", "rsp n%u ignored", (unsigned)subseq);
            return; /* duplicate or unsolicited response */
        }

        uint16_t n = (uint16_t)(f->len - WL_DAP_DATA_HDR_SIZE);
        if (n > WL_DAP_PACKET_MAX) {
            n = WL_DAP_PACKET_MAX;
        }
        memcpy(slot->rsp, p + WL_DAP_OFF_PACKET, n);
        slot->rsp_len = n;
        slot->has_rsp = true;
        s_deadline_ms = now_ms() + IDLE_TIMEOUT_MS;
        flush_deliver();
        return;
    }

    /* WL_TYPE_DAP_ACK: optional in v1, the response itself acknowledges. */
}

void dap_session_poll(void) {
    uint32_t now = now_ms();

    if (s_state == WL_CFG_DAP_STARTING || s_state == WL_CFG_DAP_STOPPING) {
        if ((int32_t)(now - s_deadline_ms) >= 0) {
            request_stop(WL_OK);
            session_end(WL_CFG_DAP_ERR_TIMEOUT);
            WL_LOGW("dap", "state %u timeout", (unsigned)s_state);
        }
        return;
    }

    if (s_state != WL_CFG_DAP_ACTIVE) {
        return;
    }

    /* Complete a finished IN transfer and start the next one. */
    flush_deliver();

    if ((int32_t)(now - s_deadline_ms) >= 0) {
        request_stop(WL_OK);
        session_end(WL_CFG_DAP_ERR_TIMEOUT);
        WL_LOGW("dap", "idle timeout, session closed");
        return;
    }

    /* Retransmit any packet that is still waiting for its response. */
    for (uint8_t i = 0; i < DAP_WINDOW; i++) {
        dap_slot_t *slot = &s_slot[i];

        if (!slot->active || slot->has_rsp) {
            continue;
        }
        if ((int32_t)(now - slot->deadline_ms) < 0) {
            continue;
        }
        if (slot->retries >= XFER_RETRIES) {
            uint8_t n = slot->subseq;
            uint8_t cmd = slot->len > 0 ? slot->data[0] : 0;
            uint16_t len = slot->len;

            WL_LOGW("dap", "retries exhausted: n%u cmd%02x len%u",
                    (unsigned)n, (unsigned)cmd, (unsigned)len);
            request_stop(WL_ERR_TIMEOUT);
            session_end(WL_CFG_DAP_ERR_TIMEOUT);
            return;
        }
        slot->retries++;
        WL_LOGW("dap", "retx n%u try%u", (unsigned)slot->subseq,
                (unsigned)slot->retries);
        (void)send_data(slot->subseq, slot->data, slot->len);
        slot->deadline_ms = now + XFER_TIMEOUT_MS;
    }

    dispatch_host();
}
