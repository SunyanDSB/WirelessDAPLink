#ifndef WL_CDC_PORTS_H
#define WL_CDC_PORTS_H

/*
 * USB CDC ports:
 *   instance 0    config port
 *   instance 1..5 channel 1..5
 *   instance 6    log port
 *
 * P1 uses a per-channel loopback so the USB path can be verified before the
 * WMP link exists. P2 replaces the loopback with the WMP route.
 */

void cdc_ports_init(void);
void cdc_ports_poll(void);

#endif
