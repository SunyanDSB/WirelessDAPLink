#pragma once

/*
 * Product key and derivation labels.
 *
 * Development placeholder: replace WL_PRODUCT_KEY with the production key
 * before shipping, and keep all firmwares on the same value. The key is
 * compiled into bridge and node only; the RP2040 never sees it.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WL_PRODUCT_KEY_SIZE 32u

#define WL_PMK_LABEL "WL-PMK"
#define WL_LMK_LABEL "WL-LMK"

/* Placeholder bytes ("WL-DEV-KEY--REPLACE--BEFORE-SHIP"); do not use outside the lab. */
#define WL_PRODUCT_KEY                                                     \
    {                                                                      \
        0x57, 0x4C, 0x2D, 0x44, 0x45, 0x56, 0x2D, 0x4B, 0x45, 0x59, 0x2D,  \
            0x2D, 0x52, 0x45, 0x50, 0x4C, 0x41, 0x43, 0x45, 0x2D, 0x2D,    \
            0x42, 0x45, 0x46, 0x4F, 0x52, 0x45, 0x2D, 0x53, 0x48, 0x49,    \
            0x50                                                           \
    }

#ifdef __cplusplus
}
#endif
