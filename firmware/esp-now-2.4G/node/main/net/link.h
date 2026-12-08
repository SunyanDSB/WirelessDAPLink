#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Node link: WMP dispatch, encrypted heartbeat, bridge liveness. */

void link_init(void);
void link_on_wmp(const uint8_t *data, size_t len, const uint8_t mac[6],
                 uint8_t rssi);
void link_poll(void); /* heartbeat + liveness; call every ~100 ms */

/* Any frame from the bridge proves it is alive (air heartbeat included). */
void link_mark_bridge(uint8_t rssi);

bool link_bridge_online(void);
bool link_is_paused(void);
