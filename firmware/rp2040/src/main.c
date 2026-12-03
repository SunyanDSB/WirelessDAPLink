#include <stdint.h>

#include "pico/stdlib.h"
#include "tusb.h"

#include "log/usb_log.h"
#include "wl_protocol.h"

/*
 * RP2040 开发阶段固件：
 *   - 只通过 USB 与 PC 连接，不使用 UART。
 *   - 一个 CDC 作为日志口；日志只走这个口。
 *   - 自动下载：把日志口按 1200 baud 打开即可复位进 BOOTSEL
 *     （由 pico_usb_reset 提供），也可以用 picotool reboot -u。
 *   - 注意：首次烧录空白芯片仍需手动进入 BOOTSEL 一次。
 */

int main(void) {
    tud_init(0);
    usb_log_init();

    absolute_time_t next = make_timeout_time_ms(1000);
    uint32_t uptime_ms = 0;
    bool banner_sent = false;

    while (true) {
        tud_task();

        /* Print the banner once USB is configured, so it is not lost before
         * the host can read the log port. */
        if (!banner_sent && tud_ready()) {
            banner_sent = true;
            usb_log_printf("\r\n");
            usb_log_printf("WirelessDAPLink RP2040 dev firmware\r\n");
            usb_log_printf("USB  : VID:PID = 1209:0001, log CDC + reset interface\r\n");
            usb_log_printf("log  : this CDC port (UART is not used)\r\n");
            usb_log_printf("proto: WMP v%u, max payload %u\r\n",
                           (unsigned)WL_PROTO_VER, (unsigned)WL_WMP_MAX_PAYLOAD);
            usb_log_printf("reset: open this port at 1200 baud, or run picotool reboot -u -f\r\n");
            usb_log_printf("\r\n");
        }

        if (time_reached(next)) {
            next = delayed_by_ms(next, 1000);
            uptime_ms += 1000;
            usb_log_printf("[%lu ms] alive, usb=%s\r\n", (unsigned long)uptime_ms,
                           tud_ready() ? "configured" : "idle");
        }
    }
}
