#include "log/wl_log.h"

#include <stdarg.h>
#include <stdio.h>

#include "pico/stdlib.h"

#include "log/usb_log.h"

#define WL_LOG_LINE_MAX 160

void wl_log_init(void) {
    usb_log_init();
}

void wl_log_write(char letter, const char *tag, const char *fmt, ...) {
    char line[WL_LOG_LINE_MAX];
    int n;

    n = snprintf(line, sizeof(line), "%c (%lu) %s: ", letter,
                 (unsigned long)to_ms_since_boot(get_absolute_time()),
                 (tag != NULL) ? tag : "?");
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof(line) - 3u) {
        n = (int)sizeof(line) - 3;
    }

    va_list ap;
    va_start(ap, fmt);
    int body = vsnprintf(line + n, sizeof(line) - (size_t)n, (fmt != NULL) ? fmt : "",
                         ap);
    va_end(ap);
    if (body < 0) {
        return;
    }
    n += body;
    if ((size_t)n > sizeof(line) - 3u) {
        n = (int)sizeof(line) - 3;
    }

    line[n++] = '\r';
    line[n++] = '\n';
    line[n] = '\0';
    usb_log_write(line, (size_t)n);
}
