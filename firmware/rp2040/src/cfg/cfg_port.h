#ifndef WL_CFG_PORT_H
#define WL_CFG_PORT_H

#include <stddef.h>
#include <stdint.h>

/* Configuration-port parser and command handling (CDC instance 0). */
void cfg_port_init(void);
void cfg_port_feed(const uint8_t *data, size_t len);
void cfg_port_poll(void);

#endif
