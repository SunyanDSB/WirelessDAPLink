#ifndef WL_CDC_PORTS_H
#define WL_CDC_PORTS_H

/*
 * USB CDC ports:
 *   instance 0    config port
 *   instance 1..5 channel 1..5
 *   instance 6    log port
 *
 * Channel bytes are routed through the WMP link (P2): USB OUT feeds
 * SERIAL_DOWN frames, SERIAL_UP frames are written back to the matching
 * channel's TX ring.
 */

#include <stddef.h>
#include <stdint.h>

void cdc_ports_init(void);
void cdc_ports_poll(void);

/* Append uplink bytes to channel idx (0..4); returns the bytes accepted. */
size_t cdc_ports_channel_write(size_t idx, const uint8_t *data, size_t len);

#endif
