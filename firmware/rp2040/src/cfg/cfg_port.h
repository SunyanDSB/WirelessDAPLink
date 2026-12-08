#ifndef WL_CFG_PORT_H
#define WL_CFG_PORT_H

#include <stddef.h>
#include <stdint.h>

#include "wl_wmp.h"

/* Configuration-port parser and command handling (CDC instance 0). */
void cfg_port_init(void);
void cfg_port_feed(const uint8_t *data, size_t len);
void cfg_port_poll(void);

/* WMP frames addressed to the host: scan reports and bind/unbind responses. */
void cfg_port_on_wmp_frame(const wl_frame_t *frame);

/* Push one CH_STATUS_RPT for a channel (device-initiated, no PC request). */
void cfg_port_notify_channel(uint8_t channel);

/* Push one DAP_STATUS_RPT (state, channel, reason). */
void cfg_port_notify_dap(uint8_t state, uint8_t channel, uint8_t reason);

#endif
