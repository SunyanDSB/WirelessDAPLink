#include "log/usb_log.h"

#include <stdarg.h>
#include <stdio.h>

#include "tusb.h"

#define LOG_ITF 0

void usb_log_init(void) {
    /* Nothing to do: TinyUSB is initialised in main(). */
}

bool usb_log_connected(void) {
    return tud_cdc_n_connected(LOG_ITF);
}

void usb_log_write(const char *data, size_t len) {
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

void usb_log_printf(const char *fmt, ...) {
    char buf[256];

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n <= 0) {
        return;
    }
    if ((size_t)n >= sizeof(buf)) {
        n = (int)sizeof(buf) - 1;
    }
    usb_log_write(buf, (size_t)n);
}
