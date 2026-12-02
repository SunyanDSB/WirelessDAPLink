# RP2040 近端主控

角色：PC 侧 dongle 的主控，负责 USB 复合设备和与无线模块的桥接。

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

## 开发阶段固件（当前）

只通过 USB 连接，不使用 UART：

| 接口 | 用途 |
|---|---|
| 0 / 1 | CDC 日志口（`iInterface = Log`） |
| 2 | 厂商复位接口（`pico_usb_reset`，无端点） |

- VID:PID：`1209:0001`（pid.codes，开发用）
- 日志：`usb_log_printf()` → 日志 CDC，`printf` 不进 UART
- 自动下载：日志口 1200 baud，或 `picotool reboot -u`
- 首次烧录空白芯片仍需 BOOTSEL 一次

## 烧录

```powershell
powershell -ExecutionPolicy Bypass -File ..\..\tools\flash_rp2040.ps1 `
    -File build\wireless_daplink_rp2040.uf2
```

VS Code 任务：**Flash RP2040 (auto, no button)**。

## 后续扩展

- 增加配置口与 5 路通道 CDC，接入 WinUSB CMSIS-DAP v2
- RP2040 ↔ 无线模块的 WMP 传输
- 串口复用、DAP 隧道、模式切换
