#ifndef WL_USB_LOG_H
#define WL_USB_LOG_H

#include <stdbool.h>
#include <stddef.h>

/* USB CDC 日志口（接口 0），不经过 UART。 */
void usb_log_init(void);
bool usb_log_connected(void);
void usb_log_write(const char *data, size_t len);

/* 截断到 255 字节；FIFO 满时丢弃剩余部分，不阻塞主循环。 */
void usb_log_printf(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

#endif
