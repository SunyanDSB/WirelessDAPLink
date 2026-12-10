# 上电与联调步骤

> 骨架阶段，步骤会随实现补充。

**分设备闭环调试手册**（按设备查，含完整命令与判读表）：

- [RP2040 闭环调试手册](debug-rp2040.md)
- [bridge 闭环调试手册](debug-bridge.md)
- [node 闭环调试手册](debug-node.md)

## 1. RP2040

### 1.1 环境

默认使用官方 Pico VS Code 扩展管理的 SDK 与工具链：

| 项 | 路径 |
|---|---|
| Pico SDK 2.3.1 | `C:\Users\<用户>\.pico-sdk\sdk\2.3.1` |
| ARM GNU 15.2.rel1 | `C:\Users\<用户>\.pico-sdk\toolchain\15_2_Rel1` |
| picotool 2.3.1 | `C:\Users\<用户>\.pico-sdk\picotool\2.3.1\picotool` |

扩展把它自己的 `pico-vscode.cmake` 写进 `~/.pico-sdk/cmake/`，`CMakeLists.txt` 里的
`DO NOT EDIT` 段会自动 include。

```powershell
cmake -S firmware/rp2040 -B firmware/rp2040/build -G Ninja
cmake --build firmware/rp2040/build
```

> 这些文件归扩展管理：卸载扩展时它的 post-uninstall 脚本会删掉它们（2026-12-05 发生过一次，
> 因为误点了卸载）。
>
> 想避开这个风险，可以复制 `firmware/rp2040/local.cmake.example` 为 `local.cmake` 并写入自己的
> SDK 路径（例如 `D:\Env\Pico\...`）。`local.cmake` 已在 `.gitignore` 中，且会在扩展设置之后
> 覆盖路径。`D:\Env\Pico` 目前保留着同样版本的工具，未启用。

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
| WMP 链路 | UART1：TX GPIO4、RX GPIO5、CTS GPIO6、RTS GPIO7，5 Mbit/s，硬件流控默认开 |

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
| `WL_WMP_USB_UART_ADAPTER` | `0` | `0` = 真实 bridge（5 Mbit/s、CTS/RTS）；`1` = USB-UART 适配器（921600、无流控） |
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

P2 的 WMP 承载已与 RP2040 实测通过；P3 补上 ESP-NOW、发现、配对与路由，
回环模式改为默认关闭。

### 2.1 构建（WSL）

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/bridge
idf.py -B /home/dai/build/wl_bridge build
idf.py -B /home/dai/build/wl_bridge -p /dev/ttyUSB0 flash
```

### 2.2 行为

| 项 | 内容 |
|---|---|
| UART1 | TX GPIO17、RX GPIO18、RTS GPIO16、CTS GPIO15，5 Mbit/s |
| 流控 | `CONFIG_WL_UART_FLOW` 默认 y；对端没接 CTS 时关闭 |
| 握手 | 上电每秒发 HELLO，收到 RP2040 HELLO 后每秒发 HEARTBEAT |
| 无线 | `CONFIG_WL_RADIO_CHANNEL` 默认 6；ESP-NOW v2，最多 5 个加密 peer |
| 发现 | 常驻监听 `ANNOUNCE`，缓存 16 条 / 3 s，扫描时转 `DISCOVER_RPT` |
| 配对 | `BIND_REQ` → `PAIR_ASSIGN`（不加密）→ 节点 `PAIR_ACK` → 双方切加密 → 加密心跳确认 → `BIND_RSP` |
| 存活 | 节点每 500 ms 加密心跳；1.5 s 未收到发 `NODE_EVENT(offline)` |
| 回环 | `CONFIG_WL_BRIDGE_LOOPBACK` 默认 n；仅 P2 联调用 |

### 2.3 上板

1. `idf.py -p <PORT> -B /home/dai/build/wl_bridge flash`。
2. 接 UART1 四线到 RP2040（TX/RX、RTS/CTS 交叉，见 1.8 节），日志确认 `host HELLO received`。
3. 确认回环已关闭：`idf.py menuconfig` → WirelessDAPLink bridge → Loopback 不勾选。

### 2.4 已验证（2026-12-05，无节点）

- RP2040 与 P3 bridge 握手正常：bridge 复位后 RP2040 先报 `module lost`（1500 ms），
  随后 `module up: profile 1, nodes 5, addr_len 6, payload 1024, timeout 1500 ms,
  period 1000 ms, caps 0x0027`。
- 配置口 `GET_INFO` 正常。
- 空网络 `SCAN_START`：2 s 后静默结束（无节点时不发终止报告，属预期）。
- 对不存在的 MAC 绑定：bridge 等 `PAIR_ACK` 超时后回失败，RP2040 配置口收到
  `ACK` 状态 `1`（失败），说明配对路径已实际执行。
- **未验证**：真实节点的发现、配对、加密心跳与串口透传——见 3.5 节（2026-12-05 已完成）。

## 3. ESP32-S3 node

P3 实现：ANNOUNCE 广播、配对、用户 UART 透传、加密心跳；配对信息写入 NVS。
使用 4 MB Flash 与双 OTA 槽分区表（`partitions.csv`）。

### 3.1 构建与烧录

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/node
idf.py -B /home/dai/build/wl_node set-target esp32s3
idf.py -B /home/dai/build/wl_node build
idf.py -B /home/dai/build/wl_node -p <PORT> flash
```

板型变体：两种 ESP32-S3 节点共用同一份源码，**差异只在烧录的镜像**（LED 引脚与类型），
不做运行时检测。

| 板型 | 构建配置 | 状态灯 |
|---|---|---|
| 原板 | 默认 `sdkconfig`（`WL_BOARD_ORIG`） | 普通 LED，GPIO1 |
| 新板 | `sdkconfig.ws2812.defaults`（`WL_BOARD_WS2812`） | WS2812 RGB，GPIO48 |

新板用独立的 build 目录和 sdkconfig：

```bash
idf.py -B /home/dai/build/wl_node_ws2812 \
    -DSDKCONFIG=/home/dai/build/wl_node_ws2812/sdkconfig \
    -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ws2812.defaults" \
    set-target esp32s3
idf.py -B /home/dai/build/wl_node_ws2812 build
idf.py -B /home/dai/build/wl_node_ws2812 -p <PORT> flash
```

两种镜像不要混用：烧原板时用默认 sdkconfig，烧新板时用上面的独立目录；在
menuconfig 里也可以直接切 `Node board variant`。

> WSL 里的 `/dev/ttyUSBn` 编号会随插拔变化，烧录前先读 3 秒日志确认板型：
> bridge 打 `nodes: bound ...`，node 打 `link: state ...`。不要按旧文档的端口号直接烧。

### 3.2 引脚与行为

| 项 | 内容 |
|---|---|
| 用户 UART | UART1，TX GPIO4、RX GPIO5，默认 115200 8N1（menuconfig 可改） |
| 未配对 | 每秒广播 `ANNOUNCE`，固定信道 6 |
| 配对 | 收到 `PAIR_ASSIGN` 后保存 node_id / bridge MAC / 信道，回 `PAIR_ACK`，等发送完成再切加密 |
| 已配对 | 上电直接以加密 peer 上线，不再广播；心跳 500 ms |
| 透传 | `SERIAL_DOWN` → UART TX；UART RX → `SERIAL_UP`；环满丢弃计数 |
| 状态灯 | GPIO1（`CONFIG_WL_LED_GPIO`）：未连接常亮；已连接熄灭；每收到一次数据翻转，数据停止 300 ms 后回到熄灭；`CONFIG_WL_LED_ACTIVE_HIGH` 配极性，本板为**低电平点亮**（默认 n） |
| 状态灯（WS2812） | 新板 `CONFIG_WL_BOARD_WS2812`：WS2812/WS2812B 接 **GPIO48**，由 RMT 驱动，规则不变——未连接**红灯常亮**，已连接熄灭，数据活动绿/黑翻转，300 ms 后回灭；`CONFIG_WL_LED_ACTIVE_HIGH` 不适用 |
| 控制台 | UART0（板载 USB-UART，115200），便于和 bridge 一起看日志 |

### 3.3 上板配对流程

1. 节点单独上电，控制台出现 `unpaired, announcing on ch 6`。
2. 在 PC 上对桥接设备绑定：配置口 `BIND_CHANNEL(通道, 节点 MAC)`（MAC 从扫描结果里取）。
3. 节点日志出现 `PAIR_ASSIGN node N ch 6`、`paired, encrypted heartbeat starts now`。
4. bridge 日志出现 `chN bound, encrypted heartbeat received`。
5. RP2040 日志出现 `chN bound to node N`、`chN node N online`。

### 3.4 单路回环

把节点的用户 UART TX 与 RX 短接，然后：

```powershell
python tools/loopback.py --port COM51 --bytes 1048576
python tools/loopback.py --port COM51 --rate-kbps 8 --seconds 600
```

P3 验收用 `tests/usb/test_p3_single.py` 更完整：它会先等通道上线，再跑回环，
最后检查 `CH_STATUS_RPT` 的丢弃计数没有增长。

```powershell
python tests/usb/test_p3_single.py --channel 1 --rate-kbps 8 --seconds 600
```

验收时可按需要缩短时长：`--seconds 60` 跑一分钟。

### 3.5 已验证（2026-12-05）

bridge（`ttyUSB0`）+ 两块 ESP32-S3 中的一块做节点（`ttyUSB1`），RP2040 走 UART1。
节点用户 UART（GPIO4/GPIO5）短接回环。

| 检查 | 结果 |
|---|---|
| `ANNOUNCE` 发现 | 扫描返回节点 MAC `30:ed:a0:a1:e0:7c`，RSSI 约 -11 ~ -3 |
| 配对 | `PAIR_ASSIGN` → `PAIR_ACK` → 加密切换 → 加密心跳，两侧日志一致 |
| 在线状态 | RP2040 `CH_STATUS_RPT`：ch1 online，RSSI -12，绑定 1 / 在线 1 |
| 双向心跳 | bridge 每秒给在线节点发空口心跳；节点显示 `bridge online` |
| 串口透传 | 8 KB/s 跑 60 秒，491520 字节逐字节一致 |
| 计数 | 节点 `down 491520 / up 491520 / drops 0 / tx_fail 0`；bridge `host_drop 0 / air_fail 0` |
| 端到端文件传输 | 节点取消短接、用户 UART 接 USB 串口（`ttyACM0`）；PC → 通道 1 → node UART 发送 `wl_node.bin`（752480 B，10 KB/s），接收端 SHA-256 完全一致 |

```text
node:   state paired, bridge online, drops 0, down 491520, up 491520, tx_fail 0
bridge: nodes: bound 1, online 1, host_drop 0, air_fail 0
test:   sent 491520, recv 491520 in 59.94s (8.0 KB/s)  PASS
```

> 已知限制：bridge 的节点表只在 RAM。重启 bridge 后需要重新绑定；此时已配对的 node
> 收不到明文 `PAIR_ASSIGN`，要先擦除节点配对信息（`idf.py erase-flash` 后重新烧录）。
> 绑定表持久化与恢复属于 P4。

## 4. 联调

1. 近端上电，确认 5 个节点上线。
2. 串口一对多收发。
3. 选中一个节点进入 DAP，确认串口暂停。
4. 退出 DAP，恢复串口。


端到端文件传输的接收侧（WSL）：

```bash
stty -F /dev/ttyACM0 115200 raw -echo
head -c 752480 /dev/ttyACM0 > /tmp/node_recv.bin
sha256sum /tmp/node_recv.bin /home/dai/build/wl_node/wl_node.bin
```

发送侧在 Windows 上把 `wl_node.bin` 按 10 KB/s 写入 `WL Channel1` 端口。
三个计数全部为 0：RP2040 `drops 0`、节点 `drops 0 / tx_fail 0`、bridge `host_drop 0 / air_fail 0`。

### 3.6 空口吞吐（2026-12-05）

节点用户 UART 接到支持高波特率的 USB 串口（COM8），发送 256 KB 测试文件并逐字节比对：

| 请求速率 | 结果 |
|---|---|
| 20 / 30 / 40 / 60 / 80 / 90 / 100 / 120 / 160 / 200 KB/s | 全部字节一致 |

实际速率由链路决定，请求值只是上限：

| 节点用户 UART | 传输 | 实测 |
|---|---|---|
| 921600 | 752480 B | 10.3 s → **71 KB/s** |
| 1500000 | 752480 B | 11.2 s → 约 66 KB/s（波动） |

- 瓶颈是 ESP-NOW 空口（512 B 帧、1 Mbps、停等），不是 UART；再提高 UART 波特率没有收益。
- 节点 `drops 0 / tx_fail 0`，bridge `host_drop 0 / air_fail 0`，全程无丢帧。
- 节点用户 UART 为 **115200** 时上限约 11 KB/s，20 KB/s 以上必然丢数据；WCH-Link 的虚拟串口
  波特率固定，不能用来做高速测试，ST-Link VCP 可以到 1.5 Mbaud。
- 结论：P3 的 8 KB/s 设计目标留有约 8 倍余量。

### 3.7 绑定持久化与恢复（P4，2026-12-05）

RP2040 在 flash 末尾的两个 4 KB 槽保存绑定表；bridge 支持 `BIND_REQ` 的 `RESTORE` 标志。

| 场景 | 结果 |
|---|---|
| 首次绑定 | RP2040 日志 `store: saved 1 entries ... to slot 0` |
| 复位 RP2040（重新烧录同一固件） | 启动后自动 `restore ch1`，通道恢复在线，无需重新绑定 |
| 复位 bridge（清空其 RAM 节点表） | RP2040 重握手后发 `restore=1`，bridge 直接以加密 peer 恢复，节点自动上线 |
| 恢复后透传 | 64 KB @ 8 KB/s 经 COM8 接收，SHA-256 一致 |

未验证（受单节点限制）：坏槽回退、同通道替换、真正断电循环。节点 UART 参数已写入 NVS，
但修改入口要到 P6 的配置转发才可用。

多节点调度说明（2026-12-06）：曾实现每节点 24 帧队列 + 轮转任务，但在实物上出现
队列溢出与 IDLE 看门狗，已回退为「互斥 + 停等直发」。当前多节点按到达顺序交错发送，
8/20/40/60 KB/s 单路测试全部通过（节点 UART 921600，COM8）。
重做的要求与验收判据见 [issues.md](issues.md) ISSUE-001。

### 3.8 SWD 引擎（P3.5）

**2026-12-07（旧目标板，IDCODE `0x2BA01477`）**

接线 GPIO6→SWDIO、GPIO7→SWCLK、GND。1 MHz 读 1 MB × 3 通过（54.2 KB/s），
2 MHz 设置（实测 1.76 MHz）读 1 MB 通过（77.1 KB/s）。引脚驱动 5 mA 稳定、
40 mA 必挂、下降沿立即采样必挂。

**2026-12-08（STM32F103C8T6，IDCODE `0x1BA01477`）**

接线 GPIO15→SWDIO、GPIO16→SWCLK、GND；nRESET 可选接 GPIO9。目标 USB 供电。
过程中定位并修复两个关键问题：

1. **line reset 后多余的 4 个低电平空闲时钟**会让目标完全不回 ACK（抓 80 个时钟全 1）
   → 连接序列改为变体 3（`swd seq 3`，现为默认）；
2. **FAULT 后补 33 个 dummy 时钟**会把 DP 锁死（下一条请求 ack 7），这也是此前
   “复位后 AP 访问必挂”的根因 → `swd faultphase 0` 现为默认。

| 检查 | 结果 |
|---|---|
| SWCLK 实测精度 | 10 k / 100 k / 500 k / 1 M 设置下实测 9992 / 99566 / 494437 / 980872 Hz，误差 ≤2% |
| 1 MHz IDCODE ×10 | 10/10 |
| 64 KB 连续读 | 55.2 KB/s，waits 0 / faults 0 |
| 2 MHz 设置（实测 1.39 MHz）64 KB | 68.6 KB/s |
| 写 + 回读 | `0x20000000 <= 0x5A5A5A5A`，回读一致 |
| 复位 → 读 | 通过（此前必挂已修复） |
| 1 MB 连续读 | 不适用：F103C8T6 只有 64 KB Flash，超界按 FAULT 处理 |

**2026-12-08（STM32F429，IDCODE `0x2BA01477`）**

接线 GPIO15→SWDIO、GPIO16→SWCLK、GND。

| 检查 | 结果 |
|---|---|
| IDCODE ×10 | 10/10 |
| Flash 向量表 | SP `0x20020000`、复位入口 `0x080006FD`，正确 |
| 1 MHz 1 MB × 3 连续读 | 54.9 KB/s，waits 0 / faults 0，校验和一致（3 × `0x0a03d1e8`） |
| 2 MHz 设置（实测 1.39 MHz）1 MB | 68.4 KB/s，0 faults，校验和一致 |
| 写 + 回读 | 一致 |
| 复位 → 读 | 通过 |

**2026-12-08（GPIO 写路径 + 块读优化后，F429 复测）**

SWCLK/SWDIO/nRESET 改为直接写 `GPIO_OUT_W1TS/W1TC` 寄存器（去掉 dedic GPIO
bundle 与 `gpio_set_level` 调用），每半周期固定开销从 ~335 ns 降到 ~100 ns；
`mem_read` 改为每 32 字一个块传输，临界区只进一次。

| 检查 | 结果 |
|---|---|
| 时钟精度 | 10 k / 100 k / 500 k / 1 M / 2 M / 4 M 设置实测 9993 / 99860 / 497883 / 995024 / 1980198 / 3913894 Hz，误差 ≤2.2% |
| 频率上限 | 设置 ≥4 MHz 时饱和在约 3.91 MHz |
| 1 MHz 1 MB | 70.3 KB/s，0 faults |
| 3.91 MHz 1 MB × 3 | 188.0 KB/s，0 faults，校验和一致 |
| 单次传输（`swd perf`） | 4 MHz 档读约 21.4 µs、写约 18.6 µs |
| IDCODE | 1 MHz 10/10，4 MHz 5/5 |
| 写 + 回读 / 复位 → 读 | 通过 |

**2026-12-08（CPU 240 MHz）**

node CPU 从 160 MHz 提到 240 MHz（写入 `sdkconfig.defaults` 固定；保持 PM/DFS 关闭，
避免传输中途变频）。延迟模型改为恒定 ~16 CPU 周期开销。

| 检查 | 结果 |
|---|---|
| 时钟精度 | 10 k / 100 k / 500 k / 1 M / 2 M 实测 9995 / 99910 / 498628 / 997008 / 1986097 Hz（≤0.7%）；4 MHz 档 3.71 MHz（−7%，整数粒度）；上限 5.90 MHz |
| 1 MHz 1 MB | 73.5 KB/s，0 faults |
| 5.90 MHz 1 MB × 3 | 256.0 KB/s，0 faults，校验和一致 |
| 单次传输（`swd perf`） | 8 MHz 档读约 15.5 µs、写约 12.4 µs |
| IDCODE | 1 MHz 10/10 |
| 写 + 回读 / 复位 → 读 | 通过 |
| ESP-NOW | `state paired, bridge online, drops 0, tx_fail 0` |

**2026-12-08（方案 B：SWCLK/SWDIO 均用 dedicate GPIO）**

SWCLK 与 SWDIO 都路由到 dedicate GPIO 输出通道（Xtensa `ee.wr_mask_gpio_out`
指令，无 APB 延迟）；读相位把 SWDIO 切到开漏、输出 1 释放总线，写相位切回推挽。
延迟模型按约 12 个 CPU 周期固定开销标定。

| 检查 | 结果 |
|---|---|
| 时钟精度 | 10 k / 100 k / 500 k / 1 M / 2 M 实测 9996 / 99955 / 500000 / 1000000 / 1998001 Hz（≤0.1%）；4 MHz 档 3.75 MHz（整数粒度）；上限 7.49 MHz |
| 1 MHz 1 MB | 74.9 KB/s，0 faults |
| 7.49 MHz 1 MB × 3 | 323.2 KB/s，0 faults，校验和一致 |
| 写吞吐（`swd wbench` 8 KB，F103C8T6） | 7.49 MHz 写 386 KB/s、校验 307 KB/s，0 errors |
| IDCODE | 10/10 |
| 写 + 回读 / 复位 → 读 | 通过 |
| ESP-NOW | `state paired, bridge online, drops 0, tx_fail 0` |

**2026-12-08（P5 node DAP 命令层）**

`dap_cmd` 实现 CMSIS-DAP 命令集（Info、HostStatus、Connect、Disconnect、
TransferConfigure、Transfer、TransferBlock、TransferAbort、WriteABORT、Delay、
ResetTarget、SWJ_*、SWD_Configure、SWD_Sequence），串口新增 `swd dap <hex…>`
本地注入入口。

| 检查 | F103C8T6（`0x1BA01477`） | F429（`0x2BA01477`） |
|---|---|---|
| Info capabilities / packet size / count | `0x01` / 64 / 1 | 同左 |
| Connect(SWD)、Transfer 读 IDCODE | 通过 | 通过 |
| CSW/TAR 写入、TransferBlock 读向量表 | SP `0x20005000`、入口 `0x0800223D` | SP `0x20020000`、入口 `0x080006FD` |
| 连续块读流水线（4+4 与 8 字一致） | 通过 | 通过 |
| 20 字请求按 64 B 包截为 15 字并续读 | — | 通过 |
| SRAM 单字 / 4 字块写 + 回读 | 一致 | 一致 |
| match 命中 / 不命中 | — | `1` / `0` |
| Info 字符串、HostStatus、SWJ_Clock | — | 通过 |
| SWJ_Sequence、SWD_Configure、ResetTarget+重连 | 通过 | 通过 |
| 未知命令 | 回 `0xFF` | 回 `0xFF` |

```powershell
python tests/usb/test_p5_dap_node.py --port /dev/ttyUSB0
python tests/usb/test_p5_dap_node.py --port /dev/ttyUSB0 --clock 4000000
```

共 24 项检查。修复 `swd_ap_init` 后两块目标板均复测：F103（1 MHz ×3、4 MHz ×1）与
F429（1 MHz ×3、4 MHz ×1）全部 24/24；两块板 1 MHz 下「connect→AP 写→读」压测
各 100 轮，0 失败。修复前 F429 在 2 MHz 与 4 MHz 也各跑过 1 轮 24/24（同版本命令层、
未含上电修复），此项保留作参考。

定位并修复：`DAP_Connect` 原先只做 line reset + IDCODE，没有给 AP 上电。目标在
`CDBGPWRUPREQ` 未确认前接受 AP 写时，写入本身回 ack 1，但下一条传输回 `ack 7`，
DP 需要 line reset 才能恢复——表现为「第一次 AP 写后偶发锁死」。现在
`DAP_Connect` 成功后调用 `swd_ap_init()`（上电调试域、选择 AP0、CSW=0x52）。

DAP 会话（`DAP_DATA` 去重、`MODE_SET`）与 RP2040/bridge 路径尚未接入，
属 P5 后续步骤。

**2026-12-08（P5 bridge DAP 转发与模式仲裁）**

bridge 新增 `net/dap_route.c`：`DAP_DATA/DAP_ACK` 原样转发、START/STOP 仲裁
（全体 `MODE_SET(PAUSE)` → 目标 `MODE_SET(DAP)` → `START_ACK`）、会话期间丢弃
`SERIAL_DOWN`、节点离线上报。烧录后回归：RP2040 绑定自动恢复、节点在线；
经通道 1 发送 61 B，节点 `down` 计数 +61，`tx_fail` 无增长。

START/STOP 的端到端验收依赖 RP2040 DAP 会话（P5 第 4 步）；详见
[debug-bridge.md 第 8 节](debug-bridge.md#8-dap-转发与模式仲裁p5)。

**2026-12-08（P5 第 4 步：RP2040 DAP 会话与 node 执行）**

- RP2040 新增 `dap_session`：`DAP_SELECT/DAP_RELEASE` 配置命令、`DAP_CTL(START/STOP)`
  触发、`DAP_DATA` 停等转发（10 ms 超时、3 次重传）、会话期间暂停串口收发、
  `DAP_STATUS_RPT` 上报；`GET_INFO` 的 DAP 字段改为真实状态。
- node 新增 DAP 执行任务（core1，优先级 12）：ESP-NOW 回调只入队，worker 按
  会话/子序号去重（重发缓存响应，不重复执行），结果经 `DAP_DATA` 回传。
- 修复 bridge 两个问题：`dap_route` 用 1 KB 帧缓冲导致 `uart_rx` 栈溢出
  （改用 ≤79 B 缓冲，栈 4096→6144）；ACTIVE 状态仍被启动超时打断
  （超时判定只对启动阶段生效）。

| 检查 | 结果 |
|---|---|
| `DAP_SELECT(1)` | ACK 0，`DAP_STATUS_RPT` STARTING → ACTIVE |
| 会话期间串口 | 通道 1 写 64 B，RP2040 丢弃计数 +64，节点未收到 |
| `DAP_RELEASE` | ACK 0，状态回 IDLE，串口恢复（丢弃计数不再增长） |
| 仲裁链路 | bridge 日志 `start ch1` → `active ch1`，节点 `mode -> 1` / `2` / `0` |

`python tests/usb/test_p5_dap_e2e.py --config COM52 --channel COM51`：10 项全部通过，
包括经 WinUSB 读目标 IDCODE（F429 `0x2BA01477`）。数据面依赖 CMSIS-DAP 接口 GUID；
该属性此前因 Windows 设备安装缓存未注册，把 `bcdDevice` 从 `0x0100` 改为 `0x0101`
强制重新枚举后恢复（`{CDB3B5AD-...}` 出现在设备接口里）。

延迟与吞吐（1 MHz SWD，60 B 块读）：

| 请求 | 最小 / 平均 / 最大 |
|---|---|
| `DAP_Info` | 3.1 / 4.3 / 10.6 ms |
| `DAP_TransferBlock` 60 B | 7.9 / 9.3 / 13.7 ms |

瓶颈定位与修复：`uart_read_bytes()` 在没有事件队列时按**超时**返回，每次读取固定
搭上 20 ms；改为安装 UART 事件队列、按 `UART_DATA` 事件读取后，往返从约 24 ms
降到约 4 ms。另外 DAP 帧改用独立低延迟发送（不等发送完成、回复直接写 UART）。
按 60 B/包估算，256 KB 烧录约 35~41 s，接近 D3 的 40 s 判据，最终以 pyOCD
实测为准。

**2026-12-09（pyOCD 验收通过）**

按参考实现（ARM `DAP.c` / CherryDAP）重写 node 的 Transfer/TransferBlock：
请求字节原样换算成 SWD 请求、AP 读按 posted-read 流水（同一包内连续读每次只
推进一个字）、块读最后一个字用 RDBUFF 取以保持 TAR 对齐、CSW/TAR 全部由主机
下发（节点不再维护自己的 TAR）、AP 写后做一次 DP 读吸收。

| 检查 | 结果 |
|---|---|
| `pyocd commander -t stm32f429xi -c "reset halt" -c "reg pc"` | 通过，`pc` 与目标 Flash 内容一致 |
| pyOCD 读 256 KB | 7.3–8.4 KB/s，无错误 |
| pyOCD 擦写 256 KB（64 页 / 6 扇区） | 73.5 s（含擦除），5.5 KB/s |
| 烧录内容校验（node 引擎读回 0x08000000、0x08000060、0x0801FFF0、0x0803FFF0） | 与镜像逐字一致 |
| 节点自测 / 全链路自测 | 25/25、10/10 |

D3 的 40 s 判据尚未达到（当前约 73 s）：瓶颈是停等协议加上每包一次 AP 写
吸收，后续可用多包流水（`DAP_Info` 的包计数）压缩往返。

读回路径 TAR 对齐（已修复）：pyOCD 在同页内连续块读时曾每 15/63 字边界跳过一个
字。根因是非块式 `DAP_Transfer` 的连续 AP 读在包末多启动了一次 posted read，
使 TAR 多前进一个字；现在每段连续读的最后一个字改用 RDBUFF 取，TAR 精确前进
N 个字。修复后 pyOCD 块读回 1 MB 与镜像逐字一致（见下文 4 MHz 复测）。

另外 RP2040 的 DAP 会话新增「自动选路交接」：DAP 端点（pyOCD）自启动的会话，
配置口对同一通道发 `DAP_SELECT` 时直接返回成功，不再报 NOT_ALLOWED。

**2026-12-09（多包流水、256 B 包与速率）**

- DAP 会话改为窗口 8 的流水线（`DAP_Info` 包计数 8），主机可连续下发多个包；
  响应按子序号回序，节点按子序号执行并用 8 条响应缓存处理重传。
- DAP 包长从 64 B 提到 256 B（块传输一次 63 字），桥接侧 DAP 帧缓冲、UART
  发送（统一走 TX 流缓冲）、UART 事件队列（64 条、读空为止）同步修正。
- 节点与 bridge 对单播 peer 设置 ESP-NOW 速率；bridge 在收到新 `START` 时接管
  残留会话，不再因 RP2040 重启后的陈旧 ACTIVE 状态永久拒绝。

| 项 | 结果 |
|---|---|
| 连续读 256 KB | **54 KB/s**（4.7 s；此前 8.4 KB/s） |
| 256 KB 烧录整体 | 21.1 s（约 12.1 KB/s）；pyOCD 报告 18.5 kB/s |
| 烧录分阶段 | 擦除约 6.2 s，编程约 7.7 s（链路约 33 KB/s） |
| 250 KB 烧录内容 | 干净一轮后在 0x000000/0x008000/0x010000/0x01FFF0/0x020000/0x03FFF0 抽样读回，与镜像逐字一致 |
| 54 Mbps 单播 | 本机位置 RSSI 约 4 dBm，ACK 失败（`tx_fail` 增长），重传导致超时 |
| 24 Mbps 单播 | 稳定，是当前默认；54 Mbps 在信号改善后可再试 |
| SWD 默认时钟 | **6 MHz**（主机未发 `SWJ_Clock` 时）；仓库根目录 `pyocd.yaml` 把 pyOCD 的默认频率也设为 6 MHz |

**4 MHz 稳定性的根因（已修复）**：此前 4 MHz 下的超时并非 SWD 时序问题。节点本地
1/2/3/4 MHz 的「AP 写 + 读」各 100 次全部通过；4 MHz 无线读 256 KB 无错误。
真正的根因是 DAP 突发流量挤占节点心跳，bridge 在 1.5 s 心跳超窗后把节点误判
离线并终止会话（bridge 日志可见 `ch1 offline, session stopped`）。`liveness.c`
现在在 DAP 会话 ACTIVE 期间忽略心跳超窗，以 DAP 收发本身作为存活证明。

D3 的「≥40 KB/s 烧录」按参考口径（Program 段）已经达到：4 MHz 下 1 MB 镜像
Program 18.86–21.78 s（**47.0–54.3 KB/s**）。整体时长仍受擦除限制（1 MB 擦除
约 22 s，总 48–52 s，整体约 20 KB/s）。

已知限制（2026-12-09 已修复，见本节「异常退出恢复」）：主机异常退出（超时）后
可能残留一个未读的 IN 响应，下一次打开会先读到它；此前要配置口 `DAP_RELEASE` 或
复位 RP2040 才能清除。另：失败的超时烧录会先擦除再中断，内容会变成 0xFF，重烧
一次即可恢复。

bridge 的存活判定在 DAP 会话期间放宽：DAP 突发流量会挤占节点心跳，此前会把
节点误判离线并终止会话；现在会话 ACTIVE 期间即使心跳超窗也保持在线（DAP
收发本身就是存活证明）。

**2026-12-09（1 MB 镜像，同口径对比）**

按参考项目口径（Program 速度 = 镜像大小 ÷ Program 阶段耗时，不含擦除/校验），
在 F429 上烧录 1 MB 镜像，3 次成功运行：

| 指标 | 结果 |
|---|---|
| Program 时长 | 30.44 / 30.20 / 30.11 s，平均 30.25 s |
| **Program 速度** | **33.6 / 33.9 / 34.0 KB/s，平均 33.9 KB/s** |
| Erase 时长 | 18.6–25.7 s |
| 总时长 | 56.3–63.2 s |
| pyOCD 报告速率 | 20.9 kB/s（含每页算法调用开销） |
| 内容校验 | 0x000000/0x040000/0x07FFF0/0x080000/0x0BFFF0 抽样逐字一致 |

参考项目表中 ESP32-S3 无线为 43.06 KB/s（1024 KB / 23.78 s）、CH23V307 无线
48.17 KB/s、STLink V2 49.98 KB/s；上表是本实现 1 MHz 时的历史数据（约 79%）。

**4 MHz 复测（历史）**

| 条件 | Program 时长 | Program 速度 | Erase | 总时长 |
|---|---|---|---|---|
| 显式 `-f 4000000`，3 次 | 18.86 / 18.88 / 19.07 s | 54.3 / 54.2 / 53.7 KB/s | 22.1–22.4 s | 48.4–48.8 s |
| 默认（`pyocd.yaml`），2 次 | 20.49 / 21.78 s | 50.0 / 47.0 KB/s | 22.7–22.9 s | 50.8–52.1 s |

5 次 4 MHz 运行的 Program 平均约 **51.8 KB/s**，已超过参考项目 ESP32-S3 无线的
43.06 KB/s；整体（含擦除）约 20 KB/s，仍受 1 MB 擦除约 22 s 的限制。

**6 MHz（当前默认）复测**

| 条件 | Program 时长 | Program 速度 | 读 256 KB | 总时长 |
|---|---|---|---|---|
| `-f 6000000`，3 次 | 17.09–17.75 s | 57.7–59.9 KB/s | 111.6–114.1 KB/s | 42.8–43.4 s |
| 默认（`pyocd.yaml` 6 MHz），1 次 | 17.47 s | 58.6 KB/s | 114.1–115.7 KB/s | 43.0 s |

1 MB 烧录 + 整片读回逐字一致；擦除仍约 18.2 s（硬件时间，不随 SWD 时钟变化）。
相对 4 MHz：读 +15%，Program +5–10%，整体时长约 −2–4%。节点自测在 6 MHz 下
首轮偶发一次冷启动 AP 写瞬态（4 MHz 也有），重跑即过。

**2026-12-09（调试验收）**

主机：pyOCD 0.46.1（无线 CMSIS-DAP v2，默认 6 MHz SWD）。目标板：STM32F429，
烧入一段最小固件（SP `0x20020000`、复位入口 `0x08000100`，指令为
`movs r0,#1` / `movs r0,#2` / `b .`）。

| 检查 | 结果 |
|---|---|
| `reset halt` | 停在 `0x08000100` |
| 单步 ×2 | PC `0x08000100 → 0x08000102 → 0x08000104` |
| 硬件断点 | 可用 5 个；在 `0x08000102` 命中断点，`r0 = 1` |
| 断点移除、`reset` 运行 | 正常 |
| 内存读写 | `write32 0x20000000 0x12345678` 后读回一致 |
| pyOCD gdbserver + `arm-none-eabi-gdb` | 连接成功；`monitor reset halt`、`break *0x08000102`、`continue` 命中，`stepi` 后 PC `0x08000104`，`detach` 正常 |
| 目标发现（gdbserver 日志） | DP IDR `0x2ba01477`、AHB-AP IDR `0x24770011`、Cortex-M4 r0p1、FPB 6 断点、DWT 4 观察点 |

不支持的调试形态：Keil MDK 5.34（只提供 v2 WinUSB，无 HID v1）；SWO；JTAG。

**2026-12-09（异常退出恢复）**

问题：主机在「请求已发出、响应未读」之间退出（pyOCD 崩溃、进程被强杀）时，响应
留在 IN 端点上，下一个主机读到的第一条就是它，协议从此错位；主机关闭句柄时还会
清管道，此前 RP2040 不知道，OUT 端点不再重新武装、后续请求全部超时。

RP2040 侧修复：

- `dap_winusb` 记录 IN 传输的起始时间；`CLEAR_FEATURE(ENDPOINT_HALT)` 到达时同步
  清掉传输忙标志（IN）并标记 OUT 需要重新武装（主机关句柄会清管道）。
- USB 总线复位（重新枚举/拔插）时结束当前 DAP 会话，下一个主机从干净状态开始。
- 新主机请求到达时，若 IN 已滞留 ≥1 s，判定为「上一个主机已死」：丢弃残留响应，
  发 `DAP_CTL(STOP)` 后重新 START 会话。
- `DAP_CTL` 不带会话号，STOP 之后若已经发出新的 START，迟到的 `STOP_ACK` 会被
  忽略，不会把新会话关掉。

验证（`tests/usb/dap_host_crash.py` 模拟主机崩溃）：

| 步骤 | 结果 |
|---|---|
| 崩溃脚本：先做一次正常交换，再发 `DAP_Info(0x01)` 不读就退出 | 响应留在 IN 端点 |
| 1.6 s 后新主机请求 `00 FF`（包长） | 返回 `00 02 00 01`，不是残留的 `00 0B "WirelessDAPLink"` |
| 再崩溃一次后 `pyocd commander -c "reset halt"` | 直接成功，无需复位 RP2040 |
| `savemem 0x08000000 65536` | 64 KB 读回正常 |
| RP2040 日志 | `W dap: stale IN, host reconnected` → `select ch1 ... session N` → `active ch1` |

仍存在的边界：主机关闭句柄时若既没有总线复位也没有清管道，节点侧会话要等 RP2040
30 s 空闲超时才释放；主机重连后不受影响。

修复块读对齐后再复测一次（默认 4 MHz）：Program 19.69 s（52.0 KB/s），擦除
18.37 s，总 45.5 s；pyOCD 块读回整个 1 MB 与镜像逐字一致（此前只能靠节点引擎
抽样校验）。

**5 Mbit UART 实验（2026-12-09）**

两端 UART 从 3 Mbit/s 提到 5 Mbit/s（仍开 CTS/RTS）后复测：

| 项 | 3 Mbit/s | 5 Mbit/s |
|---|---|---|
| 读 256 KB | 95–100 KB/s | 100–107 KB/s |
| 1 MB Program | 18.9–21.8 s（47–54 KB/s） | 18.97 s（54.0 KB/s） |
| 1 MB 擦除 / 总时长 | 18.4–25.7 s / 45.5–52.1 s | 18.24 s / 44.6 s |

收益约 5–7%，落在波动范围内。每包时间戳测量表明：RP2040 收包到发出约 20 µs、
节点执行 0.1–0.5 ms、bridge 转发约 0.2 ms，而 pyOCD 的块读实际是「发一包等一
包」，单包往返约 2.2–2.7 ms；UART 在 3 Mbit 时占其中约 1.8 ms，但提到 5 Mbit
后总往返只小幅下降，说明剩余主要开销在主机发包节奏与 ESP-NOW 每帧延迟，而不是
串口本身。

结论：

- P3.5 的 D2 判据（1 MHz 下连续读 1 MB 无错）已在 F429 上满足（1 MB × 3 通过）；
  两块目标板（F103C8T6 / F429）均验证通过。方案 B（dedicate GPIO）后实际频率上限
  约 7.49 MHz，1 MHz 读约 75 KB/s、7.49 MHz 读约 323 KB/s。
- 高频失联与 FAULT 锁死的根因都已定位（驱动强度、连接序列、FAULT 数据相位），
  代码里仍保留失败后 line reset + 重试的兜底。
- 未做：逻辑分析仪波形验证；connect-under-reset 需要 nRESET 接 GPIO9，
  旧板上验证过 3/3，当前 F103C8T6 未接 NRST。
- 操作细节与排障命令见 [node 闭环调试手册](debug-node.md) 第 5 节。
