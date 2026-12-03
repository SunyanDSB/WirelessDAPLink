#ifndef WL_LOG_H
#define WL_LOG_H

/*
 * Leveled logging for the RP2040 firmware, modeled on WirelessSerial's
 * WS_LOG. Output goes to the USB log CDC (usb_log backend), never to UART.
 *
 * Levels are numeric macros so the preprocessor can compile out calls below
 * WL_LOG_LEVEL. Default is INFO; set CMake -DWL_LOG_LEVEL=4 for DEBUG.
 */

#include <stdint.h>

#define WL_LOG_NONE 0
#define WL_LOG_ERR 1
#define WL_LOG_WRN 2
#define WL_LOG_INF 3
#define WL_LOG_DBG 4

#ifndef WL_LOG_LEVEL
#define WL_LOG_LEVEL WL_LOG_INF
#endif

void wl_log_init(void);
void wl_log_write(char letter, const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#if WL_LOG_LEVEL >= WL_LOG_ERR
#define WL_LOGE(tag, fmt, ...) wl_log_write('E', (tag), (fmt), ##__VA_ARGS__)
#else
#define WL_LOGE(tag, fmt, ...) ((void)0)
#endif

#if WL_LOG_LEVEL >= WL_LOG_WRN
#define WL_LOGW(tag, fmt, ...) wl_log_write('W', (tag), (fmt), ##__VA_ARGS__)
#else
#define WL_LOGW(tag, fmt, ...) ((void)0)
#endif

#if WL_LOG_LEVEL >= WL_LOG_INF
#define WL_LOGI(tag, fmt, ...) wl_log_write('I', (tag), (fmt), ##__VA_ARGS__)
#else
#define WL_LOGI(tag, fmt, ...) ((void)0)
#endif

#if WL_LOG_LEVEL >= WL_LOG_DBG
#define WL_LOGD(tag, fmt, ...) wl_log_write('D', (tag), (fmt), ##__VA_ARGS__)
#else
#define WL_LOGD(tag, fmt, ...) ((void)0)
#endif

#endif
