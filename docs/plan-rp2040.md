# RP2040 固件执行计划

> 关联：[总体计划](plan.md)、[架构](architecture.md)、[协议](protocol.md)
> 兄弟计划：[bridge](plan-bridge.md)、[node](plan-node.md)

---

## 0. 职责与接口

| 对外接口 | 对端 | 协议 |
|---|---|---|
| USB 6 × CDC | PC | 配置口帧 / 通道裸字节 |
| USB 厂商接口（WinUSB） | pyOCD / OpenOCD | CMSIS-DAP v2 |
| UART1 + RTS/CTS | bridge | WMP 帧 |

**持有**：配置口协议、通道映射、绑定表、DAP 会话与窗口、模式仲裁。
**不持有**：射频状态、peer 表、SWD 时序。

---

## 1. 构建环境

| 项 | 值 |
|---|---|
| SDK | Pico SDK 2.3.1（默认由官方 VS Code 扩展管理：`~/.pico-sdk/sdk/2.3.1`） |
| TinyUSB | SDK 内置 0.18.0 |
| 工具链 | arm-none-eabi 15_2_Rel1（扩展管理：`~/.pico-sdk/toolchain/15_2_Rel1`） |
| picotool | 2.3.1（扩展管理：`~/.pico-sdk/picotool/2.3.1/picotool`） |
| 语言 | C11（默认）；C++17 仅限局部自包含应用层 |
| 构建 | CMake + Ninja，Windows 原生 |
| 产物 | `build/wireless_daplink_rp2040.uf2` |

三个路径由官方扩展写入 `~/.pico-sdk/cmake/pico-vscode.cmake`，`CMakeLists.txt` 自动 include。
不想用扩展时，把 `local.cmake.example` 复制为 `local.cmake`（不入库）并改路径，它会覆盖扩展设置。

```powershell
cmake -S firmware/rp2040 -B firmware/rp2040/build -G Ninja
cmake --build firmware/rp2040/build
```

CMake 需要：

- `target_link_libraries(... pico_stdlib tinyusb_device hardware_flash)`
- `pico_enable_stdio_uart(<target> 1)`，`pico_enable_stdio_usb(<target> 0)`
  （TinyUSB 已由本工程接管，`pico_stdio_usb` 会抢占设备栈）
- `target_include_directories` 包含 `src/` 与 `protocol/include`

### 1.1 语言约束

- 默认 **C11**，CMake 显式 `set(CMAKE_C_STANDARD 11)`。
- 以下位置**禁止 C++**：USB 回调与中断、`cfg/` 协议解析、`link/` 帧编解码、`store/` Flash 操作。
- 允许局部 C++17 的位置：`stream/`（队列）、`dap/`（会话状态）、`node/`（节点表）——仅当确认有维护收益。
- 使用 C++ 时必须：`-fno-exceptions -fno-rtti`；静态分配；不使用 `<iostream>`/`<string>`/`<vector>`；
  显式 `init()`；`extern "C"` 只用于边界函数。
- `protocol/include` 是 C 头文件，C++ 模块只能包含，不能修改其定义。

---

## 2. 目录与模块

| 路径 | 内容 | 阶段 |
|---|---|---|
| `src/config.h` | 板级引脚、WMP 串口参数、缓冲区与超时、日志级别、VID/PID | P2 |
| `src/tusb_config.h` | TinyUSB 配置 | P1 |
| `src/usb/usb_descriptors.c` | 设备/配置/字符串/BOS 描述符 | P1 |
| `src/usb/ms_os_20.c` | MS OS 2.0 描述符集与厂商请求处理 | P1 |
| `src/usb/cdc_ports.c` | 6 路 CDC 收发与环 | P1 |
| `src/usb/dap_winusb.c` | DAP 端点收发 | P5 |
| `src/cfg/cfg_port.c` | 配置口拆帧与命令 | P1 |
| `src/link/wmp_uart.c` | UART DMA、WMP 帧收发 | P2 |
| `src/node/node_table.c` | 节点表、状态机 | P2/P4 |
| `src/stream/stream_tx.c` | 每通道队列与轮转 | P3 |
| `src/store/bind_store.c` | 双槽绑定表 | P4 |
| `src/dap/dap_session.c` | 会话、窗口、重传 | P5 |
| `src/board/board.c` | 时钟、引脚、LED、调试 UART | P1 |

---

## 3. 阶段任务

### P1 USB 复合设备

**入口**：P0 头文件可用。

**实现要点**

1. `tusb_config.h` 固定值：
   - `CFG_TUD_CDC 7`（配置 + 5 通道 + 日志）
   - `CFG_TUD_VENDOR 0`（DAP 用自定义 class driver）
   - `CFG_TUD_CDC_RX_BUFSIZE 512`、`CFG_TUD_CDC_TX_BUFSIZE 512`
   - `CFG_TUD_CDC_EP_BUFSIZE 64`、`CFG_TUD_ENDPOINT0_SIZE 64`
   - `CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE)`
2. 端点分配（编译期断言）：

   | 功能 | IN | OUT |
   |---|---|---|
   | CDC0 配置 | 0x81（通知）、0x82（Bulk） | 0x01 |
   | CDC1~5 通道 | 0x83~0x8B（通知，奇数）、0x84~0x8C（Bulk，偶数） | 0x02~0x06 |
   | DAP | 0x8D | 0x07 |
   | CDC6 日志 | 0x8E（通知）、0x8F（Bulk） | 0x08 |

   合计 **15 IN / 8 OUT**，DPRAM 约 1.2 KB（上限 4 KB）。
3. 描述符：
   - `bcdUSB = 0x0210`
   - 7 个 `TUD_CDC_DESCRIPTOR`：配置 0/1、通道 2~11、日志 13/14
   - DAP：厂商接口 12，`TUD_VENDOR_DESCRIPTOR`（类 `0xFF`、子类/协议 0、两个 Bulk 64 B）
   - 复位接口 15：`TUD_RPI_RESET_DESCRIPTOR`（无端点）
   - `iInterface` 与产品字符串都含 **`CMSIS-DAP`**（pyOCD/OpenOCD 靠它识别 v2）
4. WCID：
   - 自定义 BOS，MS OS 2.0 描述符集里放**两个功能子集**：DAP（接口 12）和复位（接口 15）
   - 配置子集 `bConfigurationValue = 0`；填 1 时 Windows 会拒绝绑定 WinUSB（实测错误码 28）
   - DAP 的 `DeviceInterfaceGUIDs = {CDB3B5AD-293B-4663-AA36-1AAE46463776}`
   - `tud_vendor_control_xfer_cb` 处理 `bRequest = 1`、`wIndex = 7`
   - `usbd_app_driver_get_cb` 返回 DAP + 复位两个 class driver
5. CDC 环：使用 vendored **LwRB**（`firmware/rp2040/third_party/lwrb`，MIT，v3.4.0），5 路通道各 4 KB 下行 / 8 KB 上行；
   通知端点不发 `SERIAL_STATE`，空闲回 NAK。
6. 配置口：`AA 55` 同步、`LEN ≤ 1024`、CRC16、半包/粘包；实现 `GET_INFO`（10 B）、`ACK`、未知命令回失败。
7. 日志：`wl_log` 分级（`NONE/ERR/WRN/INF/DBG`），编译期 `WL_LOG_LEVEL` 过滤，默认 INFO；
   只输出事件日志，日志 CDC 不做心跳；`config.h` 中把 `WL_LOG_LEVEL` 置 4 打开 DEBUG。
8. 板级默认引脚（以硬件引脚表为准）：

   | 功能 | 引脚 |
   |---|---|
   | 调试 UART0 TX/RX | GPIO0 / GPIO1 |
   | WMP UART1 TX/RX | GPIO4 / GPIO5 |
   | WMP CTS / RTS | GPIO6 / GPIO7 |
   | bridge EN / BOOT | GPIO8 / GPIO9 |
   | LED | GPIO25 |

**产物**：7 CDC + DAP WinUSB + 复位接口的复合设备；`tools/usb_check.py` 能列出 7 个 CDC、DAP、Reset。

> 日志 CDC 是第 7 个 CDC：7 组「通知 + 批量 IN」= 14 个 IN，加 DAP 的 1 个 = **15 个，正好用满 EP1~EP15**，没有余量。发布构建如不需要日志，用编译开关关闭；开发期换 PID（当前 0x0003）可绕过 Windows 的 WCID 缓存。

**验收**

- Windows 设备管理器出现 7 个 COM（Config + Channel1..5 + Log）与「CMSIS-DAP v2」。
- DAP 与 Reset 两个接口都由 WinUSB 绑定（错误码 0）。
- `tools/usb_check.py` 能按类 `0xFF/0x00/0x00` + 两个 Bulk 端点识别到 DAP 接口。
- `pyocd list` 能列出该探针；若因 DAP 命令尚未实现而在连接阶段报错，属预期。
- 7 个 COM 均可打开；通道口回环测试（临时）无丢字节。
- 配置口 `GET_INFO` 返回 10 字节且字段正确。
- 拔插 20 次，COM 号与接口号对应关系不乱。
- 1200-baud 免按键烧录仍可用。

**风险与处置**

| 风险 | 处置 |
|---|---|
| WCID 未生效（接口错误码 28） | 检查 `bcdUSB=0x0210`、MS OS 长度、配置子集 `bConfigurationValue = 0` |
| Windows 缓存旧 WCID | 开发期换 PID（当前 0x0003）或卸载设备 |
| 15 IN / 8 OUT 没有余量 | 发布构建用编译开关关闭日志 CDC |
| `pico_stdio_usb` 抢栈 | 关闭 USB stdio，应用自管 TinyUSB |
| CDC 通知端点缺失导致 usbser 不收数据 | 每个 CDC 带中断 IN，空闲回 NAK |

---

### P2 WMP 承载层 + 假模块

**入口**：P1 枚举稳定。

**实现要点**

1. UART1：`uart_init(uart1, 3000000)`；`uart_set_hw_flow(uart1, true, true)`。
   编译开关 `WL_WMP_FLOW`（在 `src/config.h`，默认 1）：用假模块联调且未接 CTS 时设为 0，
   避免 TX 被悬空 CTS 卡住。
2. RX：单 DMA 通道 + 1 KB 线性缓冲；主循环每轮读取 DMA 写指针，abort 后重新启动并把这段数据交给解析器。
   （不采用「2×512 ping-pong + 完成中断」：小于一块的完整帧不能等下一块数据才被解析，否则空闲链路上的
   `HELLO_ACK` 会滞留；3 Mbit/s 下 UART 32 B FIFO 足以覆盖 abort/重启窗口。）
3. TX：单 DMA 通道 + 4 KB 环；不忙等，环满时返回 0，由调用方下一轮重试（CDC 环保留未发出的数据）。
4. WMP 解析：状态机找 `A5 5A`，校验 `LEN ≤ 1024`、CRC；坏帧后移一字节重找。
   解析缓冲必须能容纳完整一帧（最大 10 + 1024 + 2 = 1036 B）。
5. `HELLO` 状态机：
   - 上电每 500 ms 发一次，共 3 次；之后按 1 s 间隔慢速重试，直到收到模块 HELLO 或 HELLO_ACK。
   - 收到 `HELLO`（同 TYPE，方向区分）保存能力并回一发 HELLO；模块重启后再次收到按重建链路处理。
   - 运行期任何有效模块帧都刷新存活；超过 `max(link_timeout_ms, 1.5 × status_period_ms)`
     （默认 1.5 s）收不到任何帧则判定模块丢失、重新握手。
6. 能力保存：`max_payload`、`addr_len`、`link_timeout_ms`、`status_period_ms`、`caps`。
7. 配置口桥接：`DISCOVER_REQ`、`BIND_REQ`、`UNBIND_REQ` 转发；未收到应答时 2 s 超时回 `ACK(3)`。
8. 队列：控制帧（HELLO、配置请求）走 2 槽高优先级队列，串口帧走 4 KB 长度前缀环；
   发送时先控制后串口。DAP 帧在 P5 加入高优先级队列。

**假模块**：`tools/fake_module.py`

- 串口参数 3 Mbit/s（或 `--baud 1500000`，取决于 USB-UART 适配器能力），无流控时用 `--no-flow`。
- 实现 `HELLO_ACK`（caps = `BROADCAST|ENCRYPT|RSSI|LINK_EVENT`，`max_payload=1024`，`addr_len=6`，
  `link_timeout_ms=1500`，`status_period_ms=1000`）。
- 每 1 s 发 `HEARTBEAT`（RP2040 的链路监督依赖它）。
- 实现 `DISCOVER_RPT`、`BIND_RSP`、`NODE_EVENT`、串口回显。
- 参数：`--drop 0.05`、`--delay-ms 5`、`--disconnect-every 100`。

**验收**

- `tools/wmp_selftest.py`：连续 1000 帧、5% 丢包下仍能重新同步，退出码 0。
- 断开假模块 2 s 内 RP2040 进入重连；恢复后 1 s 内重新 `HELLO`。
- 配置口「扫描 → 绑定」在假模块上返回正确应答。

---

### P3 单节点串口通路

**入口**：P2 握手稳定；bridge 已能返回发现/绑定结果。

**实现要点**

1. 下行：CDC 接收环有数据且节点 `ONLINE` → 组 `SERIAL_DOWN`，载荷上限
   `min(max_payload, 512)`（`max_payload` 是载荷字节数，帧头与 CRC 另计）；无空间则保留在环中，不丢。
2. 上行：收到 `SERIAL_UP` → 按 `SRC` 查通道 → 写入该通道回程环（8 KB）；满则丢弃并计数。
3. 丢弃计数：每通道 16 位累计，溢出回绕；`CH_STATUS_RPT` 上报累计值。
4. `NODE_EVENT` → 更新节点状态、RSSI、主动上报 `CH_STATUS_RPT`。
5. 暂停标志：由 P5 使用；暂停时下行照常读 CDC 但丢弃并计数。

**验收**

- `tools/loopback.py` 单路 1 MB 回环，字节完全一致。
- 单路持续 8 KB/s 10 分钟，`CH_STATUS_RPT` 丢弃计数为 0。
- 拔掉 node：1.5 s 内配置口报离线，6 个 COM 不重新枚举；插回自动恢复。

---

### P4 绑定与恢复

**入口**：P3 单节点稳定。

**实现要点**

1. Flash 布局：`PICO_FLASH_SIZE_BYTES - 8192` 起两个 4 KB 槽。
   编译期/启动检查 `(uintptr_t)&__flash_binary_end - XIP_BASE <= PICO_FLASH_SIZE_BYTES - 8192`。
2. 槽格式：
   - 头：`magic`、`sequence`、`length`、`version`、`crc16`
   - 5 × 24 B 绑定项：通道、node_id、`addr_len`、地址 16 B、`profile_id`、标志、保留
3. 读：两槽均校验 magic + CRC，取 `sequence` 大者；都无效用空表。
4. 写：内容未变不写；写较旧槽；`sequence = max + 1`；回读校验；失败重试一次。
5. 擦写只能通过 `flash_safe_execute()`；超时 500 ms；不在中断或 USB 回调里发起。
6. 启动顺序：USB → 读表 → `HELLO` → 对每项发 `BIND_REQ(restore=1)` → 等待 `BIND_RSP` → 上报状态。
7. 替换：`UNBIND_REQ` → 等模块确认旧链路断开（或 2 s 超时）→ `BIND_REQ` 新地址。
8. 解绑：清槽、落盘、`UNBIND_REQ`。

**验收**（个人项目口径，按手头节点数裁量）

- 复位 RP2040 或重启 bridge 后，已绑定通道自动恢复，`GET_INFO` 已绑定数不变，无需擦节点 NVS。
- 人为把较新槽写成随机数据，重启后从另一槽恢复。
- 同通道替换：旧节点掉线、新节点透传正常，旧 peer 不残留。
- 反复断电/复位 ≥10 次，绑定表不丢、不重复。

---

### P5 DAP

**入口**：P3.5 已能读 IDCODE；P4 的 5 节点稳定。

**实现要点**

1. WinUSB 端点：**64 B 模式下每次 OUT 传输就是一个 DAP 包**；`tud_vendor_rx_cb` 返回数据与长度。
   若试验 512 B 包，需要把 8 个 64 B 分片按短包/ZLP 边界重组，边界判断不可靠时回退 64 B
   （CMSIS-DAP v2 对超过端点包长的传输没有强制分帧规则）。
   包长按 64 B 规划（RP2040 为全速设备，`ID_DAP_Info` 的 PACKET_SIZE 报 64）。
2. 会话：`IDLE → STARTING → ACTIVE → STOPPING`；同一时刻最多一个节点。
3. `ID_DAP_Info` 的 `PACKET_SIZE` 先报 **64 B**（全速 Bulk 的安全值）。
   P5 后半段再试验报 512 B：若 pyOCD/OpenOCD 能正确收发超过 64 B 的 WinUSB 传输，
   且分片边界可判定，命令条数会降一个数量级；否则保持 64。
4. 窗口：**v1 深度 = 1（停等）**。主机是停等式，64 B 包一帧一包，窗口没有收益；
   协议保留子序号与累计 ACK 字段，将来包长超过 `max_payload` 需要分片时再扩到 4~8。
   超时 10 ms；重传 3 次；仍失败则结束会话并上报原因。
5. `DAP_DATA` 载荷：会话 1 B + 子序号 1 B + 标志 1 B + DAP 报文；`DAP_ACK` 带累计确认号。
6. 模式仲裁：
   - `DAP_SELECT(k)` → 校验在线 → `DAP_CTL(START,k)` → 模块向所有节点 `MODE_SET(PAUSE)`、向 k 发 `MODE_SET(DAP)`
   - 全部 `MODE_ACK` 或 2 s 超时 → 回 `ACK` 并上报 `DAP_STATUS_RPT`
   - `DAP_RELEASE` / 30 s 无报文 / 节点离线 → 广播 `MODE_SET(RESUME)`
7. 暂停期间：照常排空 CDC 并丢弃、计数；上行 `SERIAL_UP` 直接丢弃并计数。
8. 退出时即使目标节点失联，也要对其余节点发 `RESUME`。

**验收**

- pyOCD：`pyocd list` 能列出探针；`pyocd commander` 执行 `reset halt`、读 IDCODE、读 1 KB 内存、烧录 256 KB 镜像。
- 烧录后目标校验和正确。
- 串口暂停/恢复：进入 DAP 后 COM 口仍在、无数据；退出后恢复。
- `tools/dap_bench.py` 记录：包长（64 与 512 两种）、最小/平均/最大 RTT、256 KB 耗时，写入 `bringup.md`。
- 若 512 B 包不可用，明确记录失败现象（传输被截断/超时）。

---

### P6 配置转发与收尾

**入口**：P5 验收通过。

**实现要点**

1. `CFG_WRITE` / `CFG_READ`：参数 ID 高 4 位为通道，清位后转发；挂起槽保存 `pc_seq`，
   应答重拼为配置口帧；超时 2 s 回 `ACK(3)`。
2. `REBOOT` / `FACTORY_RESET`：先 ACK 再执行；重启前落盘。
3. `ERROR_RPT`：本地错误上报。
4. OTA 中继：`OTA_BEGIN(size, crc32)` → 512 B 分片 → `OTA_END`；每片等 node 确认，3 次重试。
5. 自身升级：首版走 BOOTSEL/UF2，不做 USB DFU。

**验收**

- 改远端波特率 115200 → 921600，掉电后仍生效。
- 1 MB 节点固件 OTA 完成，重启版本号变化。
- `REBOOT` 后配置口自动重连，绑定表不变。
- `FACTORY_RESET` 清空绑定表并回到未配网状态。

---

## 4. 运行模型与约束

- 单核主循环，顺序：`usb_poll → cfg_poll → link_poll → node_poll → dap_poll`。
- USB 中断只搬运数据与 ACK，不做 CRC、不写 Flash、不发新请求。
- Flash 擦写期间 USB 可能丢包，安排在无 DAP 会话时执行。
- 所有共享状态只在主循环修改；中断只置标志或入队。
- 内存预算：6 通道环 72 KB、DAP 缓冲 8 KB、WMP 收发与解析缓冲约 20 KB、栈 8 KB，总计 < 110 KB（SRAM 264 KB）。

---

## 5. 风险

| 风险 | 影响 | 处置 |
|---|---|---|
| WCID/驱动绑定失败 | DAP 不可用 | P1 作为门禁；保留「配置口 HID」回退方案 |
| 6 CDC 枚举不稳定 | 产品不可用 | 逐接口加入并做 20 次拔插测试 |
| Flash 擦写阻塞 USB | 掉包/卡顿 | `flash_safe_execute`，空闲写，双槽 |
| DAP 窗口重传导致重复写 | 目标状态错误 | 节点按会话+子序号去重，RP2040 只在未确认时重传 |
| UART 3 Mbit/s 误码 | 链路不稳 | RTS/CTS + CRC + 帧重同步；必要时降到 1.5 Mbit/s |
