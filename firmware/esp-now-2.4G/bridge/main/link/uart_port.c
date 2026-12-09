#include "link/uart_port.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "link/wmp.h"
#include "wl_wmp.h"

#define TAG "uart"

#define UART_PORT UART_NUM_1
#define UART_RX_BUF 4096
#define TX_STREAM 4096

static StreamBufferHandle_t s_tx;
static QueueHandle_t s_events;
static wl_parser_t s_parser;
static wl_frame_t s_frame;

static void uart_rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[512];
    uart_event_t evt;

    for (;;) {
        /* Event-driven: the old uart_read_bytes() loop only woke on its 1 ms
         * (previously 20 ms) timeout, which showed up in every DAP round
         * trip. */
        if (xQueueReceive(s_events, &evt, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (evt.type != UART_DATA) {
            continue;
        }
        /* Drain everything the driver has buffered, not just this event's
         * size: a burst of small DAP frames can fill the event queue, and
         * then no further event is posted until the next UART interrupt. */
        for (;;) {
            int n = uart_read_bytes(UART_PORT, buf, sizeof(buf), 0);
            if (n <= 0) {
                break;
            }
            wl_parser_feed(&s_parser, buf, (size_t)n);
            while (wl_parser_next(&s_parser, &s_frame) == 1) {
                wmp_on_frame(&s_frame);
            }
        }
    }
}

static void uart_tx_task(void *arg)
{
    (void)arg;
    uint8_t buf[256];

    for (;;) {
        size_t n = xStreamBufferReceive(s_tx, buf, sizeof(buf),
                                        portMAX_DELAY);
        if (n > 0) {
            uart_write_bytes(UART_PORT, buf, n);
        }
    }
}

void uart_port_init(void)
{
    wl_parser_init(&s_parser);

    const uart_config_t cfg = {
        .baud_rate = CONFIG_WL_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = CONFIG_WL_UART_FLOW ? UART_HW_FLOWCTRL_CTS_RTS
                                        : UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 64,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(UART_PORT, UART_RX_BUF, 0, 64,
                                        &s_events, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_PORT, &cfg));
    /* Deliver RX data to the task as soon as a few bytes land instead of
     * waiting for the default 120-byte FIFO threshold: DAP frames are small
     * and the extra wait shows up directly in the round-trip time. */
    ESP_ERROR_CHECK(uart_set_rx_full_threshold(UART_PORT, 4));
    ESP_ERROR_CHECK(uart_set_rx_timeout(UART_PORT, 2));
    ESP_ERROR_CHECK(uart_set_pin(UART_PORT,
                                 CONFIG_WL_UART_TX_GPIO,
                                 CONFIG_WL_UART_RX_GPIO,
                                 CONFIG_WL_UART_FLOW ? CONFIG_WL_UART_RTS_GPIO
                                                     : UART_PIN_NO_CHANGE,
                                 CONFIG_WL_UART_FLOW ? CONFIG_WL_UART_CTS_GPIO
                                                     : UART_PIN_NO_CHANGE));

    s_tx = xStreamBufferCreate(TX_STREAM, 1);
    if (s_tx == NULL) {
        ESP_LOGE(TAG, "cannot create TX stream buffer");
        return;
    }

    /* Core 1 keeps WiFi/ESP-NOW work on core 0. */
    xTaskCreatePinnedToCore(uart_rx_task, "uart_rx", 6144, NULL, 10, NULL, 1);
    xTaskCreatePinnedToCore(uart_tx_task, "uart_tx", 3072, NULL, 8, NULL, 1);

    ESP_LOGI(TAG, "UART1 %d baud, flow %s, TX %d RX %d RTS %d CTS %d",
             CONFIG_WL_UART_BAUD, CONFIG_WL_UART_FLOW ? "on" : "off",
             CONFIG_WL_UART_TX_GPIO, CONFIG_WL_UART_RX_GPIO,
             CONFIG_WL_UART_RTS_GPIO, CONFIG_WL_UART_CTS_GPIO);
}

int uart_port_send(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (s_tx == NULL || data == NULL || len == 0) {
        return -1;
    }
    size_t sent = xStreamBufferSend(s_tx, data, len, pdMS_TO_TICKS(timeout_ms));
    return sent == len ? 0 : -1;
}

int uart_port_send_now(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return -1;
    }
    int n = uart_write_bytes(UART_PORT, data, len);
    return n == (int)len ? 0 : -1;
}
