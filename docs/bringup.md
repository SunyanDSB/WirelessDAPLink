# 上电与联调步骤

> 骨架阶段，步骤会随实现补充。

## 1. RP2040

### 1.1 环境

1. 用 Pico VS Code 扩展打开 `firmware/rp2040`。
2. 选择 Pico SDK 2.3.1 / 工具链 15_2_Rel1。
3. 编译产物：`build/wireless_daplink_rp2040.uf2`。

### 1.2 开发阶段固件行为

当前固件只通过 USB 连接，不使用 UART：

| 项 | 内容 |
|---|---|
| VID:PID | `1209:0001`（pid.codes 开发用，量产前替换） |
| 接口 0/1 | CDC 日志口（`iInterface = Log`） |
| 接口 2 | 厂商自定义复位接口（无端点） |
| 日志 | 只从日志 CDC 输出，UART 不输出任何内容 |
| 自动下载 | 日志口按 1200 baud 打开 → 复位进 BOOTSEL；或 `picotool reboot -u` |

> 1200 baud 是复位触发条件，不是通信波特率。日志口用任意波特率打开都能看日志；
> 不要在日志口上以 1200 baud 连接，否则设备会立刻重启进 BOOTSEL。

### 1.3 首次烧录（空白芯片）

空白芯片没有程序，只能用一次 BOOTSEL：

1. 按住 BOOTSEL 插入 USB。
2. 把 `build/wireless_daplink_rp2040.uf2` 拖入 `RPI-RP2` 盘。
3. 重新枚举后出现日志口。

### 1.4 后续烧录（不按按键）

```powershell
powershell -ExecutionPolicy Bypass -File tools\flash_rp2040.ps1 `
    -File firmware\rp2040\build\wireless_daplink_rp2040.uf2
```

脚本流程：打开日志口 1200 baud → 等 `RPI-RP2` 盘出现 → 复制 UF2 → 等设备重启。

也可以直接用 picotool：

```powershell
picotool reboot -u -f --vid 0x1209 --pid 0x0001 --rp2040
picotool load -x firmware\rp2040\build\wireless_daplink_rp2040.uf2
```

> `-f` 是必须的：设备正在运行应用、不是 BOOTSEL，picotool 需要强制通过复位接口重启它。

> VS Code 里也可以运行任务 **Flash RP2040 (auto, no button)**。

### 1.5 已验证项（2026-12-03）

在实物 RP2040 上实测通过：

- BOOTSEL 首次烧录 UF2，重新枚举为 `1209:0001`
- 日志口输出启动 banner 与每秒心跳
- 1200-baud 复位 → 自动复制 UF2 → 重新运行（无需按键）
- `picotool reboot -u -f` 通过复位接口进入 BOOTSEL

### 1.5 看日志

打开日志口（COM 号在设备管理器里看，`iInterface` 为 `Log`），任意波特率，直接看：

```
WirelessDAPLink RP2040 dev firmware
USB  : VID:PID = 1209:0001, log CDC + reset interface
[1000 ms] alive, usb=connected
```

如果终端打开了 RTS/CTS 流控，关掉；日志口不实现硬件流控。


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
