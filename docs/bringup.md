# 上电与联调步骤

> 骨架阶段，步骤会随实现补充。

## 1. RP2040

### 1.1 环境

1. 用 Pico VS Code 扩展打开 `firmware/rp2040`。
2. 选择 Pico SDK 2.3.1 / 工具链 15_2_Rel1。
3. 编译产物：`build/wireless_daplink_rp2040.uf2`。

### 1.2 P1/P2 固件行为

USB 仍是唯一与 PC 相连的接口；P2 起固件通过 UART1 连接无线模块（bridge 或假模块）：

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
| 配置口 | `GET_INFO` / `ACK`；P2 追加 `SCAN_START` / `BIND` / `UNBIND` 转发 |
| 通道口 | P2 起转发为 WMP `SERIAL_DOWN`，`SERIAL_UP` 写回对应通道；没有模块时不回环 |
| WMP 链路 | UART1：TX GPIO4、RX GPIO5、CTS GPIO6、RTS GPIO7，3 Mbit/s，硬件流控默认开 |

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
- 默认级别 INFO。需要 DEBUG 时把 `firmware/rp2040/src/config.h` 里的 `WL_LOG_LEVEL` 改为 `4` 后重新编译。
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

### 1.8 P2 WMP 链路（已上板验证）

2026-12-05 在实物 RP2040 上验证。先用 ST-Link 虚拟串口 + PC 假模块（COM8，921600，无流控）：

| 检查 | 结果 |
|---|---|
| GPIO4/5 外部短接回环 | `module up` / `module lost` 循环，TX/RX 引脚正常 |
| HELLO 握手（双向） | 通过 |
| `SCAN_START` → 5 条 `SCAN_RESULT`，最后一条带 last 标志 | 通过 |
| `BIND` 通道 1 → `ACK` 成功 | 通过 |
| 通道 1 回显（`SERIAL_DOWN` / `SERIAL_UP`） | 通过 |
| 断开模块 → 1.5 s 内 `module lost` | 通过 |
| 模块重新上电 → 自动 `module up` | 通过 |

随后接真实 ESP32-S3 bridge（3 Mbit/s，CTS/RTS 流控，回环模式）复测：

| 检查 | 结果 |
|---|---|
| `SCAN_START` → 5 条 `SCAN_RESULT` | 通过 |
| `BIND` 通道 1 → `ACK` 成功 | 通过 |
| 通道 1 回显 | 通过 |
| bridge 复位 → 1.5 s 内 `module lost`，随后自动 `module up`（caps `0x0027`） | 通过 |

全流程回归：

```powershell
python tests/usb/test_p2_link.py --adapter COM8 --baud 921600   # 假模块，9/9
python tests/usb/test_p2_link.py --no-fake                      # 真实 bridge，5/5
```

`--no-fake` 模式跳过断线重连（脚本无法给 bridge 断电）；这一项已用 esptool 复位 bridge
手动验证：1.5 s 内 `module lost`，随后自动 `module up`，能力为 `profile 1, addr_len 6,
payload 1024, caps 0x0027`。

吞吐（bridge 回环，5 路并发，2026-12-05）：

| 每路速率 | 每路字节 | 聚合载荷 | UART 估算负载 | 结果 |
|---|---|---|---|---|
| 20 KB/s（2.5× 设计目标） | 204800 | 99.8 KB/s | ~204 / 293 KB/s | 字节全部一致 |
| 24 KB/s（3× 设计目标） | 245760 | 119.5 KB/s | ~245 / 293 KB/s（84%） | 字节全部一致 |

```powershell
python tests/usb/test_wmp_throughput.py
python tests/usb/test_wmp_throughput.py --rate-kbps 24 --seconds 10
```

5 路 × 8 KB/s 的设计目标是 40 KB/s；上面两轮分别跑到 100 KB/s 和 120 KB/s，均无丢字节。

板级与链路参数全部在 `firmware/rp2040/src/config.h`，改完重新编译即可：

| 变量 | 默认 | 说明 |
|---|---|---|
| `WL_WMP_USB_UART_ADAPTER` | `0` | `0` = 真实 bridge（3 Mbit/s、CTS/RTS）；`1` = USB-UART 适配器（921600、无流控） |
| `WL_WMP_BAUD` | 由上一项派生 | WMP UART 波特率 |
| `WL_WMP_FLOW` | 由上一项派生 | 硬件流控开关 |
| `WL_WMP_UART_TX_PIN` | `4` | UART1 TX |
| `WL_WMP_UART_RX_PIN` | `5` | UART1 RX |
| `WL_WMP_UART_CTS_PIN` | `6` | 流控 CTS |
| `WL_WMP_UART_RTS_PIN` | `7` | 流控 RTS |

```powershell
cmake -S firmware/rp2040 -B firmware/rp2040/build -G Ninja
cmake --build firmware/rp2040/build
```

当前 `config.h` 里为 `0`（接 bridge）；换回 USB-UART 适配器时改为 `1`，否则波特率和流控都对不上。
3 Mbit/s + CTS/RTS 已用真实 bridge 验证（见本节结果表）。

假模块（适配器接到 UART1 后）：

```powershell
python tools/fake_module.py --port COM8 --baud 921600 --no-flow
python tools/fake_module.py --port COM8 --baud 921600 --no-flow --drop 0.05
python tools/fake_module.py --port COM8 --baud 921600 --no-flow --disconnect-every 20
```

同一个 COM 口不能被两个程序同时打开（例如 UartAssist），否则打开会报 `PermissionError`。

离线帧回归（不需要硬件）：

```powershell
python tools/wmp_selftest.py
python tools/wmp_selftest.py --frames 5000 --drop 0.05 --corrupt 0.02
```

实测日志：

```
I (...) link: UART1 921600 baud, flow off, TX gpio4 RX gpio5
I (...) link: module up: profile 1, nodes 5, addr_len 6, payload 1024, timeout 1500 ms, period 1000 ms, caps 0x0027
I (...) link: ch1 bound to node 1
I (...) link: node 1 online, rssi -41
W (...) link: module lost: no frame for 1500 ms
I (...) link: module up: profile 1, nodes 5, addr_len 6, payload 1024, timeout 1500 ms, period 1000 ms, caps 0x0027
```


## 2. ESP32-S3 bridge

P2 已实现 UART1 WMP 承载、HELLO 握手、心跳和回环假节点，**编译通过，未上板**
（还没有 ESP32-S3 开发板）。

### 2.1 构建（WSL）

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
cd /mnt/d/Code/WirelessDAPLink/firmware/esp32s3/bridge
idf.py -B /home/dai/build/wl_bridge build
```

### 2.2 行为

| 项 | 内容 |
|---|---|
| UART1 | TX GPIO17、RX GPIO18、RTS GPIO16、CTS GPIO15，3 Mbit/s |
| 流控 | `CONFIG_WL_UART_FLOW` 默认 y；对端没接 CTS 时关闭 |
| 握手 | 上电每秒发 HELLO，收到 RP2040 HELLO 后每秒发 HEARTBEAT |
| 回环 | `CONFIG_WL_BRIDGE_LOOPBACK` 默认 y：扫描回 5 个假节点，绑定/解绑回成功，串口回显 |
| 控制台 | USB Serial/JTAG |

### 2.3 上板

1. `idf.py -p <PORT> -B /home/dai/build/wl_bridge flash`。
2. 接 UART1 四线到 RP2040，日志确认 `host HELLO received`。
3. P3 开始前把回环关掉：`idf.py menuconfig` → WirelessDAPLink bridge → 取消 loopback。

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
