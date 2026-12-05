#pragma once

#include <stdint.h>

#include "wl_air.h"

/*
 * ANNOUNCE cache. Nodes broadcast every second while unpaired; the bridge
 * keeps the latest 16 for 3 s and turns them into DISCOVER_RPT on request.
 */

void discover_init(void);

void discover_on_announce(const uint8_t mac[6], uint8_t rssi,
                          const wl_air_t *air);

/* Send one DISCOVER_RPT per fresh entry (flags: bit0 bound, bit1 last). */
void discover_reply(void);
