#include "log/usb_log.h"

#include "tusb.h"

#define LOG_ITF 6

void usb_log_init(void) {
    /* Nothing to do: TinyUSB is initialised in main(). */
}

void usb_log_write(const char *data, size_t len) {
    if (data == NULL || len == 0) {
        return;
    }
    if (!tud_ready()) {
        /* Do not buffer pre-enumeration logs; the host will see live output. */
        tud_cdc_n_write_clear(LOG_ITF);
        return;
    }

    size_t off = 0;
    while (off < len) {
        uint32_t n = tud_cdc_n_write(LOG_ITF, data + off, (uint32_t)(len - off));
        if (n == 0) {
            break; /* FIFO full: drop the rest, never block the main loop */
        }
        off += n;
    }
    tud_cdc_n_write_flush(LOG_ITF);
}
