#ifndef WL_WMP_UART_H
#define WL_WMP_UART_H

/*
 * UART1 transport for WMP (RP2040 <-> wireless module).
 *
 * Wiring defaults come from CMake (WL_WMP_UART_TX_PIN, ...). The transport is
 * purely a byte pipe: it moves bytes between the UART and wmp_link, and owns
 * no framing. RX is drained by wmp_uart_poll() in the main loop; TX is a 4 KB
 * ring fed to a DMA channel.
 */

#include <stddef.h>
#include <stdint.h>

void wmp_uart_init(void);

/* Drain received bytes into wmp_link and push queued bytes to the UART. */
void wmp_uart_poll(void);

/* Append to the TX ring; returns how many bytes were accepted. */
size_t wmp_uart_write(const uint8_t *data, size_t len);

/* Free space in the TX ring. */
size_t wmp_uart_free(void);

#endif
