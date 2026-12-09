#include "net/liveness.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "net/route.h"
#include "net/dap_route.h"
#include "link/wmp.h"
#include "radio/radio.h"
#include "wl_air.h"
#include "wl_types.h"

#define TAG "live"
#define SCAN_PERIOD_MS 200
#define STATUS_LOG_MS 10000u
#define NODE_HB_MS 1000u

static uint32_t s_last_status_ms;
static uint32_t s_last_hb_ms;

static void send_node_heartbeats(void)
{
    uint8_t hb[WL_AIR_HEARTBEAT_LEN] = {0, 0, 0x7F, 0};
    uint8_t frame[WL_AIR_MAX_FRAME];
    size_t n = wl_air_encode(frame, sizeof(frame), WL_AIR_HEARTBEAT, hb, sizeof(hb));
    if (n == 0) {
        return;
    }
    for (uint8_t id = WL_NODE_ID_MIN; id <= WL_NODE_ID_MAX; id++) {
        wl_bridge_node_t *node = route_by_node(id);
        if (node != NULL && node->online) {
            radio_begin_send();
            (void)radio_send(node->mac, frame, n);
            radio_end_send();
        }
    }
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void liveness_task(void *arg)
{
    (void)arg;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(SCAN_PERIOD_MS));
        uint32_t now = now_ms();

        if ((uint32_t)(now - s_last_status_ms) >= STATUS_LOG_MS) {
            s_last_status_ms = now;
            uint8_t bound = 0;
            uint8_t online = 0;
            for (uint8_t node_id = WL_NODE_ID_MIN;
                 node_id <= WL_NODE_ID_MAX; node_id++) {
                wl_bridge_node_t *node = route_by_node(node_id);
                if (node == NULL) {
                    continue;
                }
                bound++;
                if (node->online) {
                    online++;
                }
            }
            uint32_t host_drop = 0;
            uint32_t air_fail = 0;
            route_stats(&host_drop, &air_fail);
            ESP_LOGI(TAG, "nodes: bound %u, online %u, host_drop %lu, air_fail %lu",
                     (unsigned)bound, (unsigned)online,
                     (unsigned long)host_drop, (unsigned long)air_fail);
        }

        if ((uint32_t)(now - s_last_hb_ms) >= NODE_HB_MS) {
            s_last_hb_ms = now;
            send_node_heartbeats();
        }

        for (uint8_t node_id = WL_NODE_ID_MIN; node_id <= WL_NODE_ID_MAX;
             node_id++) {
            wl_bridge_node_t *node = route_by_node(node_id);
            if (node == NULL || !node->online) {
                continue;
            }
            if ((uint32_t)(now - node->last_seen_ms) <= WL_NODE_OFFLINE_MS) {
                continue;
            }
            /* Heavy DAP traffic can starve heartbeats for a moment; the DAP
             * exchange itself proves the node is alive, so do not drop the
             * session on a missed heartbeat window. */
            if (dap_route_node_active(node_id)) {
                node->last_seen_ms = now;
                continue;
            }

            node->online = false;
            ESP_LOGW(TAG, "node %u offline (%u ms)", (unsigned)node_id,
                     (unsigned)WL_NODE_OFFLINE_MS);
            dap_route_node_offline(node_id);
            uint8_t payload[5] = {node_id, 0, 0x7F, 0, 0};
            (void)wmp_send(WL_TYPE_NODE_EVENT, WL_ADDR_HOST, payload,
                           sizeof(payload));
        }
    }
}

void liveness_init(void)
{
    xTaskCreatePinnedToCore(liveness_task, "liveness", 3072, NULL, 4, NULL, 0);
}
