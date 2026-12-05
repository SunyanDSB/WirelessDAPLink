#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "store/config.h"
#include "led/led.h"
#include "net/link.h"
#include "net/pair.h"
#include "radio/radio.h"
#include "swd/swd_console.h"
#include "uart/user_uart.h"

/*
 * ESP32-S3 node:
 *   - ESP-NOW endpoint: ANNOUNCE, PAIR_ASSIGN/PAIR_ACK, encrypted heartbeat
 *   - user UART passthrough (SERIAL_DOWN / SERIAL_UP)
 *   - pairing state persisted in NVS
 *   - P3.5: local SWD engine with a console test entry
 */

static const char *TAG = "app";

#define DEFAULT_PAIR_CHANNEL 6

static void node_task(void *arg)
{
    (void)arg;
    for (;;) {
        pair_poll();
        link_poll();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "WirelessDAPLink node (P3)");

    node_cfg_init();
    node_cfg_t cfg;
    bool paired = node_cfg_load(&cfg);
    uint8_t channel = paired ? cfg.channel : DEFAULT_PAIR_CHANNEL;

    node_radio_init(channel);
    pair_init(paired, &cfg);
    link_init();
    user_uart_init();
    led_init();

#if CONFIG_WL_SWD_CONSOLE
    ESP_ERROR_CHECK(swd_console_start());
#endif

    xTaskCreatePinnedToCore(node_task, "node", 4096, NULL, 6, NULL, 1);
}
