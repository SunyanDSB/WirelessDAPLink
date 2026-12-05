#include "uart/user_uart.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "net/pair.h"
#include "radio/radio.h"
#include "led/led.h"
#include "wl_types.h"
#include "wl_wmp.h"

#define TAG "uart"
#define UART_PORT UART_NUM_1
#define RX_BUF 4096
#define TX_BUF 8192
#define CHUNK 512u

static volatile bool s_paused;
static volatile uint16_t s_drops;
static volatile uint32_t s_down_bytes;
static volatile uint32_t s_rx_bytes;
static uint16_t s_tx_seq;

static void count_drop(size_t n)
{
    uint32_t total = (uint32_t)s_drops + (uint32_t)n;
    s_drops = (uint16_t)(total > 0xFFFFu ? 0xFFFFu : total);
}

void user_uart_set_paused(bool paused)
{
    s_paused = paused;
}

uint16_t user_uart_drops(void)
{
    return s_drops;
}

uint32_t user_uart_down_bytes(void)
{
    return s_down_bytes;
}

uint32_t user_uart_rx_bytes(void)
{
    return s_rx_bytes;
}

void user_uart_on_serial(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return;
    }
    int written = uart_write_bytes(UART_PORT, data, len);
    if (written < 0) {
        written = 0;
    }
    s_down_bytes += (uint32_t)written;
    led_activity();
    if ((size_t)written < len) {
        count_drop(len - (size_t)written);
    }
}

static void uart_rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[CHUNK];

    for (;;) {
        int n = uart_read_bytes(UART_PORT, buf, sizeof(buf),
                                pdMS_TO_TICKS(20));
        if (n <= 0) {
            continue;
        }
        s_rx_bytes += (uint32_t)n;
        led_activity();
        if (s_paused) {
            count_drop((size_t)n);
            continue;
        }
        if (!pair_is_paired()) {
            count_drop((size_t)n);
            continue;
        }

        uint8_t frame[WL_WMP_MAX_FRAME];
        size_t total = wl_frame_encode(frame, sizeof(frame), WL_WMP_VER,
                                       WL_TYPE_SERIAL_UP, pair_node_addr(),
                                       WL_ADDR_HOST, s_tx_seq++, buf,
                                       (uint16_t)n);
        if (total == 0 || radio_send(pair_bridge_mac(), frame, total) != 0) {
            count_drop((size_t)n);
        }
    }
}

void user_uart_init(void)
{
    uint32_t baud = CONFIG_WL_USER_UART_BAUD;
    const node_cfg_t *cfg = node_cfg_current();
    if (cfg->valid && cfg->uart_baud != 0) {
        baud = cfg->uart_baud;
    }

    const uart_config_t cfg_uart = {
        .baud_rate = (int)baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(UART_PORT, RX_BUF, TX_BUF, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_PORT, &cfg_uart));
    ESP_ERROR_CHECK(uart_set_pin(UART_PORT, CONFIG_WL_USER_UART_TX_GPIO,
                                 CONFIG_WL_USER_UART_RX_GPIO, UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE));

    xTaskCreatePinnedToCore(uart_rx_task, "uart_rx", 4096, NULL, 9, NULL, 1);

    ESP_LOGI(TAG, "UART1 %lu baud, TX %d RX %d", (unsigned long)baud,
             CONFIG_WL_USER_UART_TX_GPIO, CONFIG_WL_USER_UART_RX_GPIO);
}
