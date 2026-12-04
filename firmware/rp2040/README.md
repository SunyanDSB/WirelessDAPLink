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

## 当前固件（P1）

只通过 USB 连接，不使用 UART：

| 接口 | 用途 |
|---|---|
| 0 / 1 | CDC 配置口（`iInterface = Config`） |
| 2 ~ 11 | 5 路 CDC 通道口（`Channel1..5`） |
| 12 | CMSIS-DAP v2（WinUSB，Bulk IN/OUT） |
| 13 / 14 | CDC 日志口（`Log`） |
| 15 | 厂商复位接口（WinUSB，无端点） |

- VID:PID：`1209:0003`（pid.codes，开发用）
- 日志：`wl_log` 分级输出到日志 CDC，不使用 UART、不输出心跳
- 日志级别：默认 INFO；`src/config.h` 中把 `WL_LOG_LEVEL` 改为 `4` 打开 DEBUG
- 自动下载：任意 CDC 1200 baud → BOOTSEL
- 配置口：`GET_INFO` / `ACK`，`SCAN_START` / `BIND` / `UNBIND` 转发到 WMP
- 通道口：P2 起走 WMP（`SERIAL_DOWN` / `SERIAL_UP`），不再本地回环
- 首次烧录空白芯片仍需 BOOTSEL 一次

> 7 个 CDC + DAP 用满 15 个 IN 端点；发布构建如果要保留日志口，
> 需要确认 EP 预算，或者用编译开关关闭日志 CDC。

## 烧录

```powershell
powershell -ExecutionPolicy Bypass -File ..\..\tools\flash_rp2040.ps1 `
    -File build\wireless_daplink_rp2040.uf2
```

VS Code 任务：**Flash RP2040 (auto, no button)**。

## 后续扩展

- 配置口接入扫描/绑定/状态命令
- RP2040 ↔ 无线模块的 WMP 传输
- 串口复用、DAP 隧道、模式切换
