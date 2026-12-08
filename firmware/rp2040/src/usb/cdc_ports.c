#include "usb/cdc_ports.h"

#include <stdint.h>

#include "lwrb/lwrb.h"
#include "tusb.h"

#include "cfg/cfg_port.h"
#include "config.h"
#include "dap/dap_session.h"
#include "link/wmp_link.h"
#include "wl_cfg.h"

#define CDC_ITF_CFG 0
#define CDC_ITF_CH_BASE 1
#define CDC_ITF_LOG 6

#define CH_COUNT 5

static uint8_t s_rx_mem[CH_COUNT][WL_CDC_CH_RX_RING];
static uint8_t s_tx_mem[CH_COUNT][WL_CDC_CH_TX_RING];
static lwrb_t s_rx[CH_COUNT];
static lwrb_t s_tx[CH_COUNT];

void cdc_ports_init(void) {
    for (size_t i = 0; i < CH_COUNT; i++) {
        (void)lwrb_init(&s_rx[i], s_rx_mem[i], sizeof(s_rx_mem[i]));
        (void)lwrb_init(&s_tx[i], s_tx_mem[i], sizeof(s_tx_mem[i]));
    }
}

static void drain_config(void) {
    uint8_t tmp[64];

    while (tud_cdc_n_available(CDC_ITF_CFG)) {
        uint32_t n = tud_cdc_n_read(CDC_ITF_CFG, tmp, sizeof(tmp));
        if (n == 0) {
            break;
        }
        cfg_port_feed(tmp, n);
    }
}

static void poll_channel(size_t idx) {
    uint8_t itf = (uint8_t)(CDC_ITF_CH_BASE + idx);

    /* USB -> channel RX ring, writing straight into the linear free block. */
    while (tud_cdc_n_available(itf)) {
        lwrb_sz_t space = lwrb_get_linear_block_write_length(&s_rx[idx]);
        if (space == 0) {
            break; /* ring full: leave data in the TinyUSB FIFO */
        }
        uint8_t *dst = lwrb_get_linear_block_write_address(&s_rx[idx]);
        uint32_t n = tud_cdc_n_read(itf, dst, (uint32_t)space);
        if (n == 0) {
            break;
        }
        lwrb_advance(&s_rx[idx], n);
    }

    /* P3: channel RX ring -> SERIAL_DOWN, only while the node is online.
     * Offline data is dropped and counted. During a DAP session the host is
     * still drained but everything is dropped: the nodes must not get serial
     * data while the probe owns the link. */
    while (lwrb_get_full(&s_rx[idx]) > 0) {
        uint8_t channel = (uint8_t)(idx + 1u);
        wl_ch_status_t st;
        if (!wmp_link_ch_status(channel, &st)) {
            lwrb_skip(&s_rx[idx], lwrb_get_full(&s_rx[idx]));
            break;
        }

        if (dap_session_blocks_serial()) {
            lwrb_sz_t drop = lwrb_get_full(&s_rx[idx]);
            wmp_link_ch_add_drops(channel, (uint16_t)drop);
            lwrb_skip(&s_rx[idx], drop);
            break;
        }

        /* Send only within the ring's linear block: a chunk that crosses the
         * wrap point would otherwise read past the buffer end. */
        lwrb_sz_t n = lwrb_get_linear_block_read_length(&s_rx[idx]);
        if (n > WL_WMP_SERIAL_CHUNK_MAX) {
            n = WL_WMP_SERIAL_CHUNK_MAX;
        }
        if (n == 0) {
            break;
        }

        if (st.state != WL_CFG_CH_ONLINE) {
            wmp_link_ch_add_drops(channel, (uint16_t)n);
            lwrb_skip(&s_rx[idx], n);
            continue;
        }

        const void *src = lwrb_get_linear_block_read_address(&s_rx[idx]);
        size_t accepted =
            wmp_link_send_serial(st.node_id, src, n);
        if (accepted == 0) {
            break; /* link or queue full: retry next round */
        }
        lwrb_skip(&s_rx[idx], accepted);
        if (accepted < n) {
            break;
        }
    }

    /* TX ring -> USB, zero-copy from the linear block. */
    while (lwrb_get_full(&s_tx[idx]) > 0) {
        lwrb_sz_t n = lwrb_get_linear_block_read_length(&s_tx[idx]);
        void *src = lwrb_get_linear_block_read_address(&s_tx[idx]);
        uint32_t written = tud_cdc_n_write(itf, src, (uint32_t)n);
        if (written == 0) {
            break;
        }
        lwrb_skip(&s_tx[idx], written);
        if (written < n) {
            break;
        }
    }
    tud_cdc_n_write_flush(itf);
}

void cdc_ports_poll(void) {
    drain_config();
    for (size_t i = 0; i < CH_COUNT; i++) {
        poll_channel(i);
    }
    /* CDC_ITF_LOG is output-only. */
}

size_t cdc_ports_channel_write(size_t idx, const uint8_t *data, size_t len) {
    if (idx >= CH_COUNT || data == NULL || len == 0) {
        return 0;
    }
    return lwrb_write(&s_tx[idx], data, len);
}
