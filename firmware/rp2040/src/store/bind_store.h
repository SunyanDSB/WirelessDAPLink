#ifndef WL_BIND_STORE_H
#define WL_BIND_STORE_H

#include <stdbool.h>
#include <stdint.h>

#include "wl_wmp.h"

/*
 * Binding table persistence in the last two 4 KB flash sectors.
 *
 * Slot: 16-byte header (magic, sequence, length, version, crc16) followed by
 * 5 x 24-byte entries. Reads pick the valid slot with the higher sequence;
 * writes always target the older slot and verify by reading back.
 */

#define WL_BIND_SLOT_COUNT 5u

typedef struct {
    uint8_t channel;
    uint8_t node_id;
    uint8_t addr_len;
    uint8_t addr[WL_PHYS_ADDR_MAX];
    uint8_t profile_id;
    uint8_t flags;
} bind_entry_t;

void bind_store_init(void);

bool bind_store_get(uint8_t channel, bind_entry_t *out);
bool bind_store_set(uint8_t channel, uint8_t node_id, const uint8_t *addr,
                    uint8_t addr_len);
bool bind_store_clear(uint8_t channel);

uint8_t bind_store_count(void);

/* Iterate by ascending channel: start with *cursor = 0. */
bool bind_store_next(uint8_t *cursor, bind_entry_t *out);

#endif
