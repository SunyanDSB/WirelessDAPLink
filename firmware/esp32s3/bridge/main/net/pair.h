#pragma once

#include <stdint.h>

#include "wl_air.h"

/*
 * Pairing: BIND_REQ from the RP2040 -> PAIR_ASSIGN -> PAIR_ACK -> encrypted
 * heartbeat -> BIND_RSP. The handshake runs without blocking the UART task.
 */

void pair_init(void);

void pair_bind(uint8_t channel, const uint8_t *addr, uint8_t addr_len,
               uint8_t flags);
void pair_unbind(uint8_t channel);

void pair_on_air(const wl_air_t *air, const uint8_t mac[6], uint8_t rssi);

/* Advance pending handshake timeouts; call every ~50 ms. */
void pair_poll(void);
