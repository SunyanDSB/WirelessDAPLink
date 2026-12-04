#include "esp_log.h"
#include "sdkconfig.h"

#include "uart_port.h"
#include "wmp.h"

/*
 * ESP32-S3 bridge (P2):
 *   - UART1 <-> RP2040 WMP transport
 *   - HELLO capability exchange and module heartbeat
 *   - loopback mode with fake nodes until ESP-NOW lands in P3
 */

static const char *TAG = "app";

void app_main(void)
{
    ESP_LOGI(TAG, "WirelessDAPLink bridge (P2)");

    uart_port_init();
    wmp_init();

#if CONFIG_WL_BRIDGE_LOOPBACK
    ESP_LOGW(TAG, "loopback mode: fake nodes, ESP-NOW disabled");
#endif
}
