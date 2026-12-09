#include <stdint.h>

#include "pico/stdlib.h"
#include "tusb.h"

#include "cfg/cfg_port.h"
#include "dap/dap_session.h"
#include "link/wmp_link.h"
#include "link/wmp_uart.h"
#include "log/wl_log.h"
#include "store/bind_store.h"
#include "usb/cdc_ports.h"
#include "usb/dap_winusb.h"
#include "wl_protocol.h"

/*
 * RP2040 firmware (P2):
 *   - USB composite: config port + 5 channels + log port + CMSIS-DAP v2 + reset.
 *   - Config port: GET_INFO/ACK plus SCAN/BIND/UNBIND forwarded over WMP.
 *   - Channels: USB bytes become SERIAL_DOWN frames on UART1; SERIAL_UP frames
 *     are written back to the matching channel.
 *   - WMP link: HELLO handshake, heartbeat supervision, capability negotiation.
 *   - Logs only on the CDC log port, leveled through wl_log.
 */

extern volatile uint32_t g_wl_msos_requests;

int main(void) {
    tud_init(0);
    cdc_ports_init();
    cfg_port_init();
    wl_log_init();
    bind_store_init();
    dap_session_init();
    wmp_link_init();
    wmp_uart_init();

    bool banner_sent = false;

    while (true) {
        tud_task();
        cdc_ports_poll();
        cfg_port_poll();
        wmp_uart_poll();
        wmp_link_poll();
        dap_session_poll();
        dap_winusb_poll();

        if (!banner_sent && tud_ready()) {
            banner_sent = true;
            WL_LOGI("boot", "WirelessDAPLink RP2040  firmware (P2)");
            WL_LOGI("usb", "7 CDC + CMSIS-DAP v2 + reset, VID:PID 1209:0003");
            WL_LOGI("usb", "ports: Config, Channel1..5, Log");
            WL_LOGI("proto", "WMP v%u, max payload %u",
                    (unsigned)WL_PROTO_VER, (unsigned)WL_WMP_MAX_PAYLOAD);
            WL_LOGD("usb", "msos requests=%lu",
                    (unsigned long)g_wl_msos_requests);
        }
    }
}
