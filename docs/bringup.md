# 上电与联调步骤

> 骨架阶段，步骤会随实现补充。

## 1. RP2040

### 1.1 环境

1. 用 Pico VS Code 扩展打开 `firmware/rp2040`。
2. 选择 Pico SDK 2.3.1 / 工具链 15_2_Rel1。
3. 编译产物：`build/wireless_daplink_rp2040.uf2`。

### 1.2 P1 固件行为

当前固件只通过 USB 连接，不使用 UART：

| 项 | 内容 |
|---|---|
| VID:PID | `1209:0003`（pid.codes 开发用；P1 换了 PID 以绕过 Windows 的 WCID 缓存，量产前替换） |
| 接口 0/1 | CDC 配置口（`iInterface = Config`） |
| 接口 2~11 | 5 路 CDC 通道口（`Channel1..5`） |
| 接口 12 | CMSIS-DAP v2（WinUSB，Bulk IN/OUT；DAP 命令 P5 实现） |
| 接口 13/14 | CDC 日志口（`Log`） |
| 接口 15 | 厂商复位接口（WinUSB，无端点） |
| COM 数 | 7 个：Config + Channel1..5 + Log |
| 日志 | 只从日志 CDC 输出，UART 不输出任何内容 |
| 自动下载 | 任意 CDC 按 1200 baud 打开 → 复位进 BOOTSEL |
| 配置口 | 实现 `GET_INFO` / `ACK`，其余命令先回失败 |
| 通道口 | P1 暂时回环，P2 接入 WMP |

> 1200 baud 是复位触发条件，不是通信波特率。日志口用任意波特率打开都能看日志；
> 不要在日志口上以 1200 baud 连接，否则设备会立刻重启进 BOOTSEL。

### 1.3 首次烧录（空白芯片）

空白芯片没有程序，只能用一次 BOOTSEL：

1. 按住 BOOTSEL 插入 USB。
2. 把 `build/wireless_daplink_rp2040.uf2` 拖入 `RPI-RP2` 盘。
3. 重新枚举后出现 7 个 COM + CMSIS-DAP v2。

### 1.4 后续烧录（不按按键）

```powershell
powershell -ExecutionPolicy Bypass -File tools\flash_rp2040.ps1 `
    -File firmware\rp2040\build\wireless_daplink_rp2040.uf2
```

脚本流程：找一个 1209 设备的 CDC → 1200 baud 打开 → 等 `RPI-RP2` 盘出现 →
复制 UF2 → 等设备重启。

> VS Code 里也可以运行任务 **Flash RP2040 (auto, no button)**。

### 1.5 已验证项（2026-12-03）

在实物 RP2040 上实测：

- 7 个 CDC 全部枚举（配置口 + 5 通道 + 日志）
- `CMSIS-DAP v2` 与 `Reset` 两个接口都由 WinUSB 绑定（错误码 0）
- 配置口 `GET_INFO` 返回 10 字节，CRC 正确
- 通道 1 回环：写入 `hello`，读回 `hello`
- 日志口输出 banner 与每秒心跳
- 1200-baud 免按键烧录成功
- 5 路同时收发：每路 3 × 48 KB 回环，字节完全一致，聚合约 538 KB/s
  （`python tests/usb/test_5ch.py --bytes 16384 --rounds 3 --chunk 512`）
- 待确认：`picotool reboot -u -f` 当前报告无法连接复位接口，先用 1200-baud 方式

### 1.6 看日志

打开日志口（COM 号在设备管理器里看，`iInterface` 为 `Log`），任意波特率，直接看：

```
I (258) boot: WirelessDAPLink RP2040 firmware (P1)
I (258) usb: 7 CDC + CMSIS-DAP v2 + reset, VID:PID 1209:0003
I (258) usb: ports: Config, Channel1..5, Log
I (258) proto: WMP v1, max payload 1024
```

- 日志格式：`级别 (毫秒) 标签: 消息`，`E/W/I/D` 分别对应 ERROR/WARN/INFO/DEBUG。
- 日志口不再输出心跳，只输出事件日志；空闲时没有周期性输出。
- 默认级别 INFO。需要 DEBUG 时重新配置：`cmake -S . -B build -DWL_LOG_LEVEL=4`。
- 如果终端打开了 RTS/CTS 流控，关掉；日志口不实现硬件流控。

### 1.7 端口命名

Windows 默认把 7 个 CDC 都显示成「USB 串行设备 (COMx)」。运行：

```powershell
powershell -ExecutionPolicy Bypass -File tools\rename_rp2040_ports.ps1
```

脚本会请求管理员权限（UAC），把 FriendlyName 改成：

```
WL Config (COM52)
WL Channel1 (COM51)
WL Channel2 (COM46)
WL Channel3 (COM50)
WL Channel4 (COM47)
WL Channel5 (COM49)
WL Log (COM48)
WL CMSIS-DAP
WL Reset
```

pyserial 的 `description` 也会跟着变成这些名字。重新插拔、换 PID 或重装驱动后需要再运行一次。
VS Code 任务：**Rename USB ports**。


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
