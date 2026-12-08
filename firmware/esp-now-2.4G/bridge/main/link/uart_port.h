#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * UART1 transport between the bridge and the RP2040.
 *
 * RX runs in uart_rx_task and feeds the WMP parser from wmp.c.
 * TX is a 4 KB stream buffer drained by uart_tx_task.
 */

void uart_port_init(void);

/* Queue bytes for the UART. Returns 0 on success, -1 on timeout. */
int uart_port_send(const uint8_t *data, size_t len, uint32_t timeout_ms);

/* Write straight to the UART without the TX task in between. Used for DAP
 * responses, where a queue wake-up shows up directly in the round trip. */
int uart_port_send_now(const uint8_t *data, size_t len);