#include <stdint.h>

#include "pico/stdlib.h"
#include "tusb.h"

#include "cfg/cfg_port.h"
#include "log/wl_log.h"
#include "usb/cdc_ports.h"
#include "wl_protocol.h"

/*
 * RP2040 固件（P1）：
 *   - USB 复合设备：配置口 + 5 路通道 + 日志口 + CMSIS-DAP v2 + 复位接口。
 *   - 配置口实现 GET_INFO / ACK；通道口暂时回环。
 *   - 日志只走 CDC 日志口，使用 wl_log 分级输出。
 *   - 自动下载：任意 CDC 1200 baud 或 picotool reboot -u -f。
 */

extern volatile uint32_t g_wl_msos_requests;

int main(void) {
    tud_init(0);
    cdc_ports_init();
    cfg_port_init();
    wl_log_init();

    bool banner_sent = false;

    while (true) {
        tud_task();
        cdc_ports_poll();
        cfg_port_poll();

        if (!banner_sent && tud_ready()) {
            banner_sent = true;
            WL_LOGI("boot", "WirelessDAPLink RP2040 firmware (P1)");
            WL_LOGI("usb", "7 CDC + CMSIS-DAP v2 + reset, VID:PID 1209:0003");
            WL_LOGI("usb", "ports: Config, Channel1..5, Log");
            WL_LOGI("proto", "WMP v%u, max payload %u",
                    (unsigned)WL_PROTO_VER, (unsigned)WL_WMP_MAX_PAYLOAD);
            WL_LOGD("usb", "msos requests=%lu",
                    (unsigned long)g_wl_msos_requests);
        }
    }
}
