# 上电与联调步骤

> 骨架阶段，步骤会随实现补充。

## 1. RP2040

1. 用 Pico VS Code 扩展打开 `firmware/rp2040`。
2. 选择 Pico SDK 2.3.1 / 工具链 15_2_Rel1。
3. 编译；通过 BOOTSEL + UF2 或 CMSIS-DAP + OpenOCD 烧录。

## 2. ESP32-S3 bridge

1. WSL 中进入 `firmware/esp32s3/bridge`。
2. `idf.py set-target esp32s3`。
3. 编译；通过 USB 或 OTA 烧录。
4. 确认与 RP2040 的 UART/SPI 链路。

## 3. ESP32-S3 node

1. WSL 中进入 `firmware/esp32s3/node`。
2. `idf.py set-target esp32s3`。
3. 编译并烧录到各远端节点。
4. 确认节点 ID、信道、配对信息。

## 4. 联调

1. 近端上电，确认 5 个节点上线。
2. 串口一对多收发。
3. 选中一个节点进入 DAP，确认串口暂停。
4. 退出 DAP，恢复串口。
