#pragma once

#include <stdbool.h>

/*
 * Status LED. Rules follow WS_RemoteEnd (ws_led.c) with inverted idle states:
 *   - not connected: solid on
 *   - connected, no data: off
 *   - each data event: toggle once; 300 ms after the last event it returns
 *     to off (toggle frequency follows the data rate)
 *
 * "Connected" means paired with the bridge and the bridge is alive.
 * CONFIG_WL_LED_ACTIVE_HIGH selects the pin polarity.
 */
void led_init(void);

/* One data event (a SERIAL_DOWN or SERIAL_UP chunk). */
void led_activity(void);
