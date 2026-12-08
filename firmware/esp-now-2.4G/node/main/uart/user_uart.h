#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* User UART (UART1): SERIAL_DOWN -> TX, RX -> SERIAL_UP. */

void user_uart_init(void);
void user_uart_on_serial(const uint8_t *data, size_t len);
void user_uart_set_paused(bool paused);
uint16_t user_uart_drops(void);

/* Diagnostics: bytes written to UART from the air, bytes read from UART. */
uint32_t user_uart_down_bytes(void);
uint32_t user_uart_rx_bytes(void);
