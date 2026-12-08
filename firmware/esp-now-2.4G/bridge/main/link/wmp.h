#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl_wmp.h"

/*
 * WMP endpoint of the bridge (P2): HELLO capability exchange, heartbeat and,
 * with CONFIG_WL_BRIDGE_LOOPBACK, fake node answers so the RP2040 side can be
 * brought up before ESP-NOW exists.
 */

void wmp_init(void);

/* Called from uart_rx_task for every decoded frame. */
void wmp_on_frame(const wl_frame_t *frame);

/* Send one frame with SRC = module. Returns false if it could not be queued. */
bool wmp_send(uint8_t type, uint8_t dst, const void *payload, uint16_t len);
