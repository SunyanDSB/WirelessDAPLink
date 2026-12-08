#include "wl_dap.h"

uint8_t wl_dap_seq_next(uint8_t seq) {
    return (uint8_t)(seq + 1u);
}

bool wl_dap_seq_after(uint8_t a, uint8_t b) {
    uint8_t d = (uint8_t)(a - b);

    return d >= 1u && d <= 127u;
}
