#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "store/config.h"
#include "wl_air.h"

/* Pairing state machine for the node. */

/* cfg_valid = paired state restored from NVS. */
void pair_init(bool cfg_valid, const node_cfg_t *cfg);

void pair_on_air(const wl_air_t *air, const uint8_t mac[6], uint8_t rssi);

/* ANNOUNCE broadcast while unpaired; call every ~100 ms. */
void pair_poll(void);

bool pair_is_paired(void);
uint8_t pair_node_id(void);
uint8_t pair_node_addr(void);
const uint8_t *pair_bridge_mac(void);
