#include "link/wmp_uart.h"

#include <stdbool.h>

#include "config.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/uart.h"
#include "lwrb/lwrb.h"
#include "log/wl_log.h"
#include "link/wmp_link.h"

static int s_rx_ch = -1;
static int s_tx_ch = -1;

static uint8_t s_rx_buf[WL_WMP_RX_CHUNK];
static uint8_t s_tx_mem[WL_WMP_TX_RING];
static lwrb_t s_tx;
static size_t s_tx_in_flight;

/*
 * RX uses one DMA channel over a linear buffer. The main loop drains whatever
 * has arrived each iteration (abort, copy, restart) instead of waiting for a
 * full buffer: a WMP frame smaller than the buffer must not wait for more
 * traffic to be parsed. Bytes that arrive during the abort/restart window sit
 * in the 32-byte UART RX FIFO, which covers the few microseconds involved.
 */
static void rx_drain(void) {
    if (s_rx_ch < 0) {
        return;
    }

    dma_channel_hw_t *hw = dma_channel_hw_addr((uint)s_rx_ch);
    size_t n = (size_t)((uintptr_t)hw->write_addr - (uintptr_t)s_rx_buf);
    if (n == 0) {
        return;
    }
    if (n > sizeof(s_rx_buf)) {
        n = sizeof(s_rx_buf);
    }

    /* Abort drains any in-flight transfer; re-read the pointer afterwards so
     * bytes written in between are not lost. */
    dma_channel_abort((uint)s_rx_ch);
    size_t n2 = (size_t)((uintptr_t)hw->write_addr - (uintptr_t)s_rx_buf);
    if (n2 > n && n2 <= sizeof(s_rx_buf)) {
        n = n2;
    }

    wmp_link_rx_bytes(s_rx_buf, n);

    dma_channel_set_write_addr((uint)s_rx_ch, s_rx_buf, false);
    dma_channel_set_trans_count((uint)s_rx_ch, WL_WMP_RX_CHUNK, false);
    dma_channel_start((uint)s_rx_ch);
}

static void tx_pump(void) {
    if (s_tx_ch < 0) {
        return;
    }

    if (s_tx_in_flight > 0) {
        if (dma_channel_is_busy((uint)s_tx_ch)) {
            return;
        }
        lwrb_skip(&s_tx, s_tx_in_flight);
        s_tx_in_flight = 0;
    }

    if (lwrb_get_full(&s_tx) == 0) {
        return;
    }

    lwrb_sz_t n = lwrb_get_linear_block_read_length(&s_tx);
    const uint8_t *src = lwrb_get_linear_block_read_address(&s_tx);
    dma_channel_set_read_addr((uint)s_tx_ch, src, false);
    dma_channel_set_trans_count((uint)s_tx_ch, (uint32_t)n, false);
    dma_channel_start((uint)s_tx_ch);
    s_tx_in_flight = n;
}

void wmp_uart_init(void) {
    uart_init(uart1, WL_WMP_BAUD);
    uart_set_format(uart1, 8, 1, UART_PARITY_NONE);
    uart_set_fifo_enabled(uart1, true);

    gpio_set_function(WL_WMP_UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(WL_WMP_UART_RX_PIN, GPIO_FUNC_UART);
    gpio_pull_up(WL_WMP_UART_RX_PIN);

#if WL_WMP_FLOW
    gpio_set_function(WL_WMP_UART_CTS_PIN, GPIO_FUNC_UART);
    gpio_set_function(WL_WMP_UART_RTS_PIN, GPIO_FUNC_UART);
    uart_set_hw_flow(uart1, true, true);
#endif

    (void)lwrb_init(&s_tx, s_tx_mem, sizeof(s_tx_mem));

    s_rx_ch = dma_claim_unused_channel(false);
    s_tx_ch = dma_claim_unused_channel(false);
    if (s_rx_ch < 0 || s_tx_ch < 0) {
        WL_LOGE("link", "no DMA channel for UART1 (rx=%d tx=%d)", s_rx_ch,
                s_tx_ch);
        return;
    }

    dma_channel_config rx = dma_channel_get_default_config((uint)s_rx_ch);
    channel_config_set_transfer_data_size(&rx, DMA_SIZE_8);
    channel_config_set_read_increment(&rx, false);
    channel_config_set_write_increment(&rx, true);
    channel_config_set_dreq(&rx, DREQ_UART1_RX);
    dma_channel_configure((uint)s_rx_ch, &rx, s_rx_buf,
                          &uart_get_hw(uart1)->dr, WL_WMP_RX_CHUNK, true);

    dma_channel_config tx = dma_channel_get_default_config((uint)s_tx_ch);
    channel_config_set_transfer_data_size(&tx, DMA_SIZE_8);
    channel_config_set_read_increment(&tx, true);
    channel_config_set_write_increment(&tx, false);
    channel_config_set_dreq(&tx, DREQ_UART1_TX);
    dma_channel_configure((uint)s_tx_ch, &tx, &uart_get_hw(uart1)->dr, NULL, 0,
                          false);

    WL_LOGI("link", "UART1 %u baud, flow %s, TX gpio%u RX gpio%u",
            (unsigned)WL_WMP_BAUD, WL_WMP_FLOW ? "on" : "off",
            (unsigned)WL_WMP_UART_TX_PIN, (unsigned)WL_WMP_UART_RX_PIN);
}

size_t wmp_uart_write(const uint8_t *data, size_t len) {
    if (data == NULL || len == 0) {
        return 0;
    }
    return lwrb_write(&s_tx, data, len);
}

size_t wmp_uart_free(void) {
    return lwrb_get_free(&s_tx);
}

void wmp_uart_poll(void) {
    rx_drain();
    tx_pump();
}
