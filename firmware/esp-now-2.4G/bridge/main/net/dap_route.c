#include "net/dap_route.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "wl_dap.h"
#include "wl_types.h"

#include "link/wmp.h"
#include "net/route.h"

#define TAG "dap"

#define START_TIMEOUT_MS 2000u

/* DAP frames are small; encoding them into a 1 KB WMP buffer overflows the
 * UART task stack. MODE_SET/DAP_CTL are 1-2 bytes, DAP_DATA at most 67. */
#define DAP_FRAME_MAX \
    (WL_WMP_HEADER_SIZE + WL_DAP_DATA_MAX + WL_WMP_CRC_SIZE)

typedef enum {
    DAP_IDLE = 0,
    DAP_PAUSE_WAIT, /* MODE_SET(PAUSE) sent, waiting MODE_ACK from each node */
    DAP_DAP_WAIT,   /* MODE_SET(DAP) sent to the target, waiting its ACK */
    DAP_ACTIVE,     /* forwarding DAP_DATA/ACK between host and target */
} dap_state_t;

static dap_state_t s_state;
static uint8_t s_node;
static uint32_t s_deadline_ms;
static uint8_t s_pending; /* bit (node_id - 1): PAUSE ACK still missing */
static bool s_dap_acked;
static uint16_t s_seq;

static bool send_node_frame(uint8_t type, uint8_t node, const uint8_t *payload,
                            uint16_t len) {
    uint8_t frame[DAP_FRAME_MAX];

    if (len > WL_DAP_DATA_MAX) {
        return false;
    }
    size_t n = wl_frame_encode(frame, sizeof(frame), WL_WMP_VER, type,
                               WL_ADDR_MODULE, WL_ADDR_NODE(node), s_seq,
                               payload, len);
    if (n == 0) {
        return false;
    }
    s_seq++;
    return route_send_dap(node, frame, n) == 0;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool node_online(uint8_t id)
{
    wl_bridge_node_t *node = route_by_node(id);

    return node != NULL && node->online;
}

static void send_mode(uint8_t id, uint8_t mode)
{
    uint8_t payload[1] = {mode};

    if (!send_node_frame(WL_TYPE_MODE_SET, id, payload, sizeof(payload))) {
        ESP_LOGW(TAG, "MODE_SET(%u) to node %u failed", (unsigned)mode,
                 (unsigned)id);
    }
}

static void send_ctl(uint8_t action, uint8_t reason)
{
    uint8_t payload[2] = {action, reason};
    (void)wmp_send(WL_TYPE_DAP_CTL, WL_ADDR_HOST, payload, sizeof(payload));
}

static void resume_all(void)
{
    for (uint8_t id = WL_NODE_ID_MIN; id <= WL_NODE_ID_MAX; id++) {
        if (node_online(id)) {
            send_mode(id, WL_MODE_NORMAL);
        }
    }
}

void dap_route_init(void)
{
    s_state = DAP_IDLE;
    s_node = 0;
    s_pending = 0;
    s_dap_acked = false;
    s_seq = 1;
}

bool dap_route_serial_blocked(void)
{
    return s_state != DAP_IDLE;
}

bool dap_route_node_active(uint8_t node_id)
{
    return s_state == DAP_ACTIVE && s_node == node_id;
}

void dap_route_on_host(const wl_frame_t *f)
{
    if (f->type == WL_TYPE_DAP_DATA || f->type == WL_TYPE_DAP_ACK) {
        if (s_state != DAP_ACTIVE) {
            ESP_LOGD(TAG, "type 0x%02X while idle, dropped",
                     (unsigned)f->type);
            return;
        }
        if (WL_ADDR_NODE_ID(f->dst) != s_node) {
            ESP_LOGD(TAG, "type 0x%02X for ch%u, session is ch%u",
                     (unsigned)f->type, (unsigned)WL_ADDR_NODE_ID(f->dst),
                     (unsigned)s_node);
            return;
        }
        /* Re-encode the frame unchanged: the node receives exactly what the
         * RP2040 produced. */
        if (!send_node_frame(f->type, s_node, f->payload, f->len)) {
            ESP_LOGW(TAG, "dap forward failed (type 0x%02X len %u)",
                     (unsigned)f->type, (unsigned)f->len);
        }
        return;
    }

    if (f->type != WL_TYPE_DAP_CTL || f->len < 2) {
        return;
    }

    uint8_t action = f->payload[0];
    if (action == WL_DAP_CTL_START) {
        uint8_t id = WL_ADDR_NODE_ID(f->dst);
        if (s_state != DAP_IDLE) {
            /* A new START means the previous host session is gone (RP2040
             * rebooted or the host crashed). It never expires on its own
             * once ACTIVE, so take the new session over instead of staying
             * wedged forever. */
            ESP_LOGW(TAG, "start in state %d: resetting stale session",
                     (int)s_state);
            resume_all();
            s_state = DAP_IDLE;
        }
        if (id < WL_NODE_ID_MIN || id > WL_NODE_ID_MAX || !node_online(id)) {
            send_ctl(WL_DAP_CTL_START_FAIL, WL_ERR_NOT_FOUND);
            return;
        }

        s_node = id;
        s_pending = 0;
        s_dap_acked = false;
        s_deadline_ms = now_ms() + START_TIMEOUT_MS;
        for (uint8_t n = WL_NODE_ID_MIN; n <= WL_NODE_ID_MAX; n++) {
            if (!node_online(n)) {
                continue;
            }
            s_pending |= (uint8_t)(1u << (n - 1u));
            send_mode(n, WL_MODE_PAUSE);
        }
        s_state = DAP_PAUSE_WAIT;
        ESP_LOGI(TAG, "start ch%u, pausing %u node(s)", (unsigned)id,
                 (unsigned)__builtin_popcount(s_pending));
    } else if (action == WL_DAP_CTL_STOP) {
        if (s_state != DAP_IDLE) {
            resume_all();
            ESP_LOGI(TAG, "stop, serial resumed");
        }
        s_state = DAP_IDLE;
        send_ctl(WL_DAP_CTL_STOP_ACK, WL_OK);
    }
}

bool dap_route_on_mode_ack(uint8_t src, const uint8_t *payload, uint16_t len)
{
    uint8_t id = WL_ADDR_NODE_ID(src);

    if (len < 1 || id < WL_NODE_ID_MIN || id > WL_NODE_ID_MAX) {
        return true;
    }
    uint8_t mode = payload[0];
    if (s_state == DAP_PAUSE_WAIT && mode == WL_MODE_PAUSE) {
        s_pending &= (uint8_t)~(1u << (id - 1u));
    } else if (s_state == DAP_DAP_WAIT && id == s_node &&
               mode == WL_MODE_DAP) {
        s_dap_acked = true;
    }
    return true;
}

void dap_route_node_offline(uint8_t node_id)
{
    if (s_state == DAP_IDLE || node_id != s_node) {
        return;
    }

    bool active = (s_state == DAP_ACTIVE);
    dap_state_t was = s_state;
    s_state = DAP_IDLE;
    resume_all();
    if (active) {
        send_ctl(WL_DAP_CTL_STOP, WL_ERR_NOT_FOUND);
        ESP_LOGW(TAG, "ch%u offline, session stopped", (unsigned)node_id);
    } else {
        send_ctl(WL_DAP_CTL_START_FAIL, WL_ERR_NOT_FOUND);
        ESP_LOGW(TAG, "ch%u offline while starting (%d)", (unsigned)node_id,
                 (int)was);
    }
}

void dap_route_tick(void)
{
    if (s_state == DAP_IDLE) {
        return;
    }

    uint32_t now = now_ms();

    if (s_state == DAP_PAUSE_WAIT && s_pending == 0) {
        send_mode(s_node, WL_MODE_DAP);
        s_state = DAP_DAP_WAIT;
        s_deadline_ms = now + START_TIMEOUT_MS;
        return;
    }
    if (s_state == DAP_DAP_WAIT && s_dap_acked) {
        s_state = DAP_ACTIVE;
        send_ctl(WL_DAP_CTL_START_ACK, WL_OK);
        ESP_LOGI(TAG, "active ch%u, serial paused", (unsigned)s_node);
        return;
    }
    if (s_state == DAP_ACTIVE) {
        return; /* no startup deadline once the session is running */
    }
    if ((int32_t)(now - s_deadline_ms) >= 0) {
        s_state = DAP_IDLE;
        resume_all();
        send_ctl(WL_DAP_CTL_START_FAIL, WL_ERR_TIMEOUT);
        ESP_LOGW(TAG, "start timeout, serial resumed");
    }
}
