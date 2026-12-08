#pragma once

#include <stdint.h>

/* PMK and per-node LMK derivation from the product key (protocol/wl_keys.h). */

void crypto_init(void);

const uint8_t *crypto_pmk(void);

/* LMK = HMAC-SHA256(product_key, "WL-LMK" || mac)[0:16]. */
void crypto_lmk(const uint8_t mac[6], uint8_t out[16]);
