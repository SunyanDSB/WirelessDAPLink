#ifndef WL_USB_LOG_H
#define WL_USB_LOG_H

#include <stddef.h>

/*
 * Low-level USB log backend: writes bytes to CDC instance 6.
 * Application code should use wl_log.h instead.
 */
void usb_log_init(void);
void usb_log_write(const char *data, size_t len);

#endif
