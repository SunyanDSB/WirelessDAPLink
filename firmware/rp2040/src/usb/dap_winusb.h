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

/* True when an IN transfer has been pending for at least `ms`. A host that
 * died between a request and its response leaves the queued response behind;
 * the next host would read it as the answer to its own request. */
bool dap_winusb_tx_stale(uint32_t ms);

/* Drop the pending IN transfer so it cannot be delivered to a new host. */
void dap_winusb_abort_tx(void);

/* Re-arm the OUT endpoint if a reset or failed arm left it idle. */
void dap_winusb_poll(void);

#endif
