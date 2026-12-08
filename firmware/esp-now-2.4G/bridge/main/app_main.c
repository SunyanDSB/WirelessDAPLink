#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "net/discover.h"
#include "net/liveness.h"
#include "net/pair.h"
#include "radio/radio.h"
#include "net/route.h"
#include "net/dap_route.h"
#include "link/uart_port.h"
#include "link/wmp.h"

/*
 * ESP32-S3 bridge (P3):
 *   - UART1 <-> RP2040 WMP transport
 *   - ESP-NOW: ANNOUNCE discovery, product-key pairing, node routing
 *   - loopback mode stays available for WMP bring-up without radios
 */

static const char *TAG = "app";

static void pair_task(void *arg)
{
    (void)arg;
    for (;;) {
        pair_poll();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "WirelessDAPLink bridge (P3)");

    uart_port_init();
    dap_route_init();
    wmp_init();

#if CONFIG_WL_BRIDGE_LOOPBACK
    ESP_LOGW(TAG, "loopback mode: fake nodes, ESP-NOW disabled");
#else
    route_init();
    discover_init();
    pair_init();
    radio_init();
    liveness_init();

    xTaskCreatePinnedToCore(pair_task, "pair", 3072, NULL, 5, NULL, 1);
#endif
}
