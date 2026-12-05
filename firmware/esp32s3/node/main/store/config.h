#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Minimal NVS persistence for pairing state (full parameters land in P4). */

typedef struct {
    bool valid;
    uint8_t node_id; /* 1..5 */
    uint8_t bridge_mac[6];
    uint8_t channel; /* 1..11 */
    uint32_t uart_baud;
    uint8_t uart_fmt; /* 0 = 8N1 */
} node_cfg_t;

void node_cfg_init(void);

/* Load pairing state from NVS; returns false when the node is unpaired. */
bool node_cfg_load(node_cfg_t *out);

void node_cfg_save(const node_cfg_t *cfg);

void node_cfg_erase(void);

/* Last loaded (or saved) configuration; zeroed when unpaired. */
const node_cfg_t *node_cfg_current(void);
