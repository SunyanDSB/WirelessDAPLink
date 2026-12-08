#pragma once

#include <stdint.h>

/* PMK and node LMK derived from the shared product key. */

void crypto_init(void);
const uint8_t *crypto_pmk(void);
void crypto_lmk(const uint8_t mac[6], uint8_t out[16]);
