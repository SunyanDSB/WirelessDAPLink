#include <stdio.h>

#include "pico/stdlib.h"
#include "wl_protocol.h"

int main(void) {
    stdio_init_all();

    /*
     * TODO: 近端主控
     * - USB 复合设备：CMSIS-DAP + 5 路 CDC
     * - 通过 UART/SPI 与 ESP32-S3 bridge 通信
     * - 串口一对多复用、DAP 1:1 隧道、模式切换
     */

    while (true) {
        tight_loop_contents();
    }
}
