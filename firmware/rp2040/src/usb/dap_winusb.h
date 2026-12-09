#ifndef WL_DAP_WINUSB_H
#define WL_DAP_WINUSB_H

#include <stdbool.h>
#include <stdint.h>

/*
 * CMSIS-DAP v2 WinUSB endpoint. P1 only owns the USB plumbing; the DAP
 * protocol is implemented in P5.
 *
 * dap_winusb_write() queues one IN transfer. The buffer must stay valid until
 * the transfer completes.
 */
bool dap_winusb_write(const uint8_t *data, uint16_t len);

/* True when the IN endpoint is idle and can accept a new transfer. */
bool dap_winusb_tx_ready(void);

/* Re-arm the OUT endpoint if a reset or failed arm left it idle. */
void dap_winusb_poll(void);

#endif
