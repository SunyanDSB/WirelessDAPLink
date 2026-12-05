# RP2040 近端主控

角色：PC 侧 dongle 的主控，负责 USB 复合设备和与无线模块的桥接。

## 构建

1. 用 Pico VS Code 扩展打开本目录（它会提供 SDK 2.3.1 与工具链 15_2_Rel1 的路径）。
2. 点状态栏 **Compile**；`build/` 不存在时会先自动配置（`tools/build_rp2040.ps1`）。
3. 产物在 `build/`。

也可以手动构建：

```powershell
cmake -S . -B build -G Ninja
cmake --build build
```

CMake 通过 `CMakeLists.txt` 里的 `pico-vscode.cmake`（扩展生成）找到 SDK；
不用扩展时，复制 `local.cmake.example` 为 `local.cmake` 并填写自己的路径。

## 当前固件（P3）

| 接口 | 用途 |
|---|---|
| 0 / 1 | CDC 配置口（`iInterface = Config`） |
| 2 ~ 11 | 5 路 CDC 通道口（`Channel1..5`） |
| 12 | CMSIS-DAP v2（WinUSB，Bulk IN/OUT；命令 P5 实现） |
| 13 / 14 | CDC 日志口（`Log`） |
| 15 | 厂商复位接口（WinUSB，无端点） |

- VID:PID：`1209:0003`（pid.codes，开发用）
- 日志：`wl_log` 分级输出到日志 CDC，不使用 UART、不输出心跳
- 日志级别：默认 INFO；`src/config.h` 中把 `WL_LOG_LEVEL` 改为 `4` 打开 DEBUG
- 自动下载：任意 CDC 1200 baud → BOOTSEL
- 配置口：`GET_INFO`、`SCAN_START`、`BIND`、`UNBIND`、`GET_STATUS`；扫描结果按
  WirelessSerial 的 `SCAN_RESULT` 格式回传，状态变化主动上报 `CH_STATUS_RPT`
- 通道口：只在该通道已绑定且节点在线时下发 `SERIAL_DOWN`；`SERIAL_UP` 按 SRC 回填对应通道，
  环满计入丢弃计数
- 链路参数（波特率、流控、引脚、队列）都在 `src/config.h`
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

- P4：绑定表持久化、5 节点并发与恢复
- P5：DAP 会话、窗口与模式仲裁
- P6：远端参数转发与节点 OTA
