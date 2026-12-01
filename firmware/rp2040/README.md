# RP2040 近端主控

角色：PC 侧 dongle 的主控，负责 USB 复合设备和与 ESP32-S3 bridge 的桥接。

## 构建

1. 用 Pico VS Code 扩展打开本目录。
2. 选择 Pico SDK 2.3.1、工具链 15_2_Rel1。
3. 编译；产物在 `build/`。

也可以在 PowerShell 中手动构建：

```powershell
$env:PICO_SDK_PATH="C:/Users/DAI/.pico-sdk/sdk/2.3.1"
$env:PICO_TOOLCHAIN_PATH="C:/Users/DAI/.pico-sdk/toolchain/15_2_Rel1"
cmake -S . -B build -G Ninja -DPICO_BOARD=pico -Dpicotool_DIR="C:/Users/DAI/.pico-sdk/picotool/2.3.1/picotool"
cmake --build build
```

## 烧录

- USB：BOOTSEL 后拖入 `build/wireless_daplink_rp2040.uf2`
- SWD：CMSIS-DAP + OpenOCD，target 为 `rp2040`

## 待实现

- USB 描述符：CMSIS-DAP + 5 路 CDC 复合
- RP2040 ↔ ESP32-S3 的 UART/SPI 传输
- 串口复用、DAP 隧道、模式切换
