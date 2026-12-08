# node 固件执行计划

> 关联：[总体计划](plan.md)、[架构](architecture.md)、[协议](protocol.md)
> 兄弟计划：[RP2040](plan-rp2040.md)、[bridge](plan-bridge.md)

---

## 0. 职责与接口

| 对外接口 | 对端 | 协议 |
|---|---|---|
| ESP-NOW 2.4 GHz | bridge | 自定义空口帧 |
| UART1（TTL） | 用户设备 | 裸字节，参数由配置决定 |
| SWD + nRESET | 目标 MCU | CMSIS-DAP 命令 |
| USB Serial/JTAG | PC（仅烧录/调试） | 不参与业务流程 |

**持有**：node_id、UART 参数、SWD 时序、DAP 命令执行。
**不持有**：通道号、绑定表、DAP 窗口、无线发现缓存。

---

## 1. 构建环境

| 项 | 值 |
|---|---|
| 框架 | ESP-IDF v5.5.4（EIM，WSL） |
| 目标 | esp32s3 |
| 语言 | C11（不使用 C++） |
| 构建目录 | `/home/dai/build/wl_node`（ext4） |
| 烧录 | USB Serial/JTAG（`/dev/ttyACM0`）或 Windows esptool |
| 产物 | `wl_node.bin` |

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/node
idf.py -B /home/dai/build/wl_node build
```

分区表（≥ 4 MB Flash，双 OTA 槽）：

```
# Name,   Type, SubType, Offset,   Size
nvs,      data, nvs,     0x9000,   0x6000
otadata,  data, ota,     0xf000,   0x2000
phy_init, data, phy,     0x11000,  0x1000
ota_0,    app,  ota_0,   0x20000,  0x180000
ota_1,    app,  ota_1,   0x1A0000, 0x180000
```

`sdkconfig.defaults` 必须包含：

```
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"
CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y
CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM=6
CONFIG_ESP_WIFI_TASK_PINNED_TO_CORE_0=y
CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
```

### 1.1 语言约束

- 全部 **C11**，不使用 C++。
- SWD 位翻转、DAP 命令分发、ESP-NOW 回调都在热路径上：C 且关键函数 `IRAM_ATTR`，
  避免 C++ 异常/RTTI/虚调用带来的额外开销和不可预测行为。
- DAP 命令分发用 `switch` + 查表，不用类继承。
- `protocol/include` 按 C 头文件使用，不修改定义。

---

## 2. 目录与模块

| 路径 | 内容 | 阶段 |
|---|---|---|
| `main/app_main.c` | 初始化、任务创建 | P3 |
| `main/radio/radio.c` | WiFi/ESP-NOW 初始化、PMK、信道 | P3 |
| `main/radio/crypto.c` | PMK / LMK 派生（按自身 MAC） | P3 |
| `main/net/pair.c` | `ANNOUNCE`、`PAIR_ASSIGN/ACK`、加密切换 | P3 |
| `main/net/link.c` | WMP 分发、心跳、断链重连 | P3 |
| `main/uart/user_uart.c` | 用户 UART 驱动、参数、环 | P3 |
| `main/led/led.c` | 状态灯：未配对熄灭、已连接常亮、数据翻转（规则同 WS_RemoteEnd） | P3 |
| `main/store/config.c` | NVS：node_id、bridge MAC、信道 | P3/P4 |
| `main/swd/swd_bitbang.c` | SWD 时序 | P3.5 |
| `main/swd/swd_dp_ap.c` | DP/AP 访问、错误重试 | P3.5 |
| `main/dap/dap_cmd.c` | CMSIS-DAP 命令分发 | P5 |
| `main/dap/dap_reorder.c` | 去重与按序执行 | P5 |
| `main/ota_client.c` | OTA 接收、校验、切换 | P6 |

`main/` 下按职责分目录：`radio/`（ESP-NOW 与密钥）、`net/`（配对与链路）、`uart/`（用户串口）、
`store/`（NVS）；跨目录引用带前缀，例如 `#include "net/pair.h"`。

---

## 3. 阶段任务

### P3 ESP-NOW 端点 + 用户串口

**入口**：P0 头文件可用；bridge 侧的 `HELLO`/发现已能工作。

#### 3.1 无线初始化

与 bridge 相同的固定顺序（`nvs_flash_init` → `esp_netif_init` → `esp_event_loop_create_default`
→ `esp_wifi_init` → `WIFI_MODE_STA` → `esp_wifi_start` → `WIFI_PS_NONE` → `esp_wifi_set_channel`
→ `esp_now_init` → `esp_now_set_pmk` → 回调注册）。

- PMK 与 bridge 相同（`HMAC(product_key, "WL-PMK")`）。
- **未配对时固定信道 6**（配对发现信道）；配对后使用 NVS 中的网络信道。
- 添加广播 peer `FF:FF:FF:FF:FF:FF`，`encrypt=false`，仅用于发 `ANNOUNCE`。
- 读取自身 MAC：`esp_wifi_get_mac(WIFI_IF_STA, mac)`。

#### 3.2 发现与配对

1. 无 node_id 时每 1 s 广播 `ANNOUNCE`（8 B：版本、MAC、型号、固件版本）。
2. 收到 `PAIR_ASSIGN`（不加密）：
   - 校验目标 MAC 是自己；保存 node_id、bridge MAC 与网络信道；
   - `esp_wifi_set_channel(PAIR_ASSIGN.channel, WIFI_SECOND_CHAN_NONE)`；
   - 以 `encrypt=false` 添加 bridge peer；
   - 回 `PAIR_ACK`（不加密）。
3. **等 `esp_now_send` 的完成回调**（成功或 50 ms 超时）后再切换加密——立即切换会让
   尚未发出的 `PAIR_ACK` 也被加密，对端还停在 `encrypt=false`，必然丢包。
   切换用 `LMK = HMAC(product_key, "WL-LMK" || 自身 MAC)[0:16]` 调 `esp_now_mod_peer(encrypt=true)`，
   停止广播，并开始发加密 `HEARTBEAT`。
4. 收到 bridge 的加密帧即确认切换完成，进入在线状态；2 s 内未收到则回到未配对并重新广播。
5. 收到 `PAIR_CLEAR`：删除 bridge peer、清 node_id、恢复广播。

> 切换顺序必须按「node 先切、bridge 收到 ACK 后切」，否则双方都在等对方的加密帧，
> 会因为 peer 仍为不加密而互相丢包。

#### 3.3 用户 UART

- 默认引脚（以硬件引脚表为准）：TX = GPIO4，RX = GPIO5。
  约束：避开 19/20、26~32、0/3/45/46。
- `uart_param_config(UART_NUM_1, ...)` + `uart_set_pin` + `uart_driver_install(UART_NUM_1, 2048, 2048, 0, NULL, 0)`。
- 参数来自 NVS（波特率、数据位、校验、停止位）；默认 115200 8N1。
- `SERIAL_DOWN` → UART TX；UART RX → `SERIAL_UP`（每帧 ≤ 512 B，超出由发送任务分批）。
- 环满：丢弃并累加计数；不重传。

#### 3.4 心跳与状态

- 在线后每 500 ms 发加密 `HEARTBEAT`，带 UART 丢弃计数与队列水位。
- 连续 3 次发送失败或 3 s 未收到 bridge 帧 → 回到「未在线」，继续发心跳等待恢复。
- DAP 期间心跳照发（体积小），保证 bridge 不误判离线。

**验收**

- 与 bridge 配对成功；`PAIR_ASSIGN` 后 2 s 内收到加密心跳。
- COM1 双向 8 KB/s 回环 10 分钟无断链。
- 断开 bridge 电源 3 s 后 node 进入「未在线」但**不重新广播**，继续发心跳；bridge 恢复后自动上线。
- 断电重启后不重新配对即可上线（node_id 已持久化）。

---

### P3.5 SWD 引擎

**入口**：P0 完成；有一块可 SWD 连接、可反复烧写的目标板。

**引脚（默认，以硬件引脚表为准）**

| 信号 | GPIO | 方向 |
|---|---|---|
| SWDIO | 6 | 双向 |
| SWCLK | 7 | 输出 |
| nRESET | 8 | 输出 |
| SWO（可选） | 9 | 输入 |

约束：避开 19/20、26~32、0/3/45/46；SWD 与用户 UART 不复用。

**实现要点**

1. 用 `dedic_gpio_new_bundle` 创建 bundle：
   - SWDIO：`in_en=1, out_en=1`
   - SWCLK、nRESET：`out_en=1`
   - S3 每核 8 个 dedicated 通道，够用。
2. 位操作全部 `IRAM_ATTR`，用 `dedic_gpio_bundle_write(bundle, mask, value)` 一次写多位，
   减少函数调用与矩阵开销。
3. 时钟相位：先写数据、再拉高、再拉低；读时在上升沿后采样。
4. 序列：
   - 线复位：SWDIO 高，≥ 50 个时钟；
   - JTAG→SWD：0xE79E；
   - 读 `IDCODE`（DP 地址 0x00）；
   - DP `SELECT` 选 AP；AP `CSW`/`TAR`/`DRW` 读写内存。
5. 错误处理：解析 ACK（OK/WAIT/FAULT）；WAIT 按 `DAP_TransferConfigure` 的重试次数重试；
   FAULT 置 sticky 并上报。
6. 绑定 core1，**不整段关中断**：SWD 允许位间停顿，只需保证单个时钟的高/低相位完整。
7. 本地测试入口：`esp_console`（USB Serial/JTAG）提供
   `swd idcode`、`swd read <addr> <len>`、`swd write <addr> <val>`、`swd reset`。

**实现说明（v1，2026-12-06）**

- SWCLK、nRESET 用 `dedic_gpio` bundle 驱动；SWDIO 改用 GPIO 驱动并显式切换输入/输出方向。
  原因：ESP32-S3 的 dedicated GPIO 输出使能由硬件自动置位（`SOC_DEDIC_GPIO_OUT_AUTO_ENABLE=1`），
  无法在运行时释放总线，做不到 SWD 读相位需要的 turnaround。
- dedicated 通道属于申请它的核心，因此 console 命令由一个绑到 core1 的 worker 任务执行，
  而不是无亲和性的 REPL 任务。
- node 的控制台仍是 UART0，REPL 直接跑在 UART0 上（不是 USB Serial/JTAG）。
- 额外提供 `swd bench <addr> [kb] [iters]`，用于 1 MB 连续读的验收测试。

**验收**

- `swd idcode` 读到目标正确的 IDCODE（与目标手册一致）。
- 1 MHz 下连续读 1 MB 内存 100 次无错误。
- 逻辑分析仪确认 SWCLK 频率误差 <5%，建立/保持时间满足目标要求。
- 4 MHz 下如不稳定，记录上限并保留 1 MHz 作为默认。

---

### P4 持久化与恢复

**入口**：P3 通过。

**NVS 键**

| 键 | 类型 | 内容 |
|---|---|---|
| `node_id` | u8 | 1~5 |
| `bridge_mac` | blob(6) | 绑定的 bridge 地址（用于配对校验） |
| `uart_baud` | u32 | 波特率 |
| `uart_fmt` | u8 | 数据位/校验/停止位位域 |
| `fw_ver` | u32 | 固件版本（只读） |

**实现要点**

- 上电读 NVS；`node_id` 有效则直接用 `bridge_mac` + 派生 LMK 添加**加密** bridge peer，
  发加密 `HEARTBEAT` 等待上线，不广播、不重新配对。
- 参数修改走「暂存 → 提交」；提交时一次性写 NVS 并重配 UART。
- 恢复出厂：`nvs_erase_all` + 重启；重启后无 node_id，恢复广播。
- NVS 写入失败返回错误码，不静默忽略。

**验收**（个人项目口径）

- 断电重启 ≥10 次，node_id 与 UART 参数不丢。
- 恢复出厂后可被重新扫描、绑定。
- NVS 写入失败返回错误码并保持原参数（人工构造失败即可，不追求 NVS 满盘测试）。

---

### P5 DAP 从端

**入口**：P3.5 通过；RP2040 DAP 会话可用。

**实现要点**

0. 命令集（未知命令回 `0xFF`）：`0x00 Info`、`0x01 HostStatus`、`0x02 Connect`、`0x03 Disconnect`、
   `0x04 TransferConfigure`、`0x05 Transfer`、`0x06 TransferBlock`、`0x07 TransferAbort`、
   `0x08 WriteABORT`、`0x09 Delay`、`0x0A ResetTarget`、`0x10 SWJ_Pins`、`0x11 SWJ_Clock`、
   `0x12 SWJ_Sequence`、`0x13 SWD_Configure`、`0x1D SWD_Sequence`。
   JTAG 相关（`0x14`~`0x16`）不实现，回 `0xFF`。
1. `DAP_DATA` 到达：校验会话号与子序号，放入重排缓冲。
   **v1 窗口深度为 1，缓冲只用 1 格**；协议保留多格能力，供将来分片使用。
2. 按序执行；每执行一包，累计确认号前进；重复包直接丢弃（幂等）。
3. 执行结果组包回 `DAP_DATA`（同一会话号、子序号、标志=响应）。
4. `DAP_CTL(START)`：复位 SWD 状态机，准备会话；`STOP`：释放线路。
5. `MODE_SET`：
   - `PAUSE`：停止 `SERIAL_UP`，UART 继续收但丢弃并计数；
   - `DAP`：同 `PAUSE`，并允许 DAP；
   - `RESUME`：恢复串口上报。
6. 目标掉电/SWD 连续 FAULT：主动发 `DAP_CTL(STOP, reason)`。

**验收**

- pyOCD 经无线读 IDCODE、读内存、烧录 256 KB 成功。
- 人为重复发送同一 `DAP_DATA` 10 次，目标内存只被写一次。
- 暂停期间 UART 数据不进入空口，丢弃计数递增。
- 目标断电后 1 s 内 node 主动结束 DAP。

---

### P6 参数与 OTA

**入口**：P5 通过。

**实现要点**

1. `CFG_REQ/RSP`：实现 `GET_INFO`、`CFG_WRITE`、`CFG_READ`、`0x00FF` 提交、`FACTORY_RESET`、`REBOOT`。
2. 提交前参数只在 RAM；5 s 未提交丢弃暂存；提交后重配 UART。
3. OTA：
   - `OTA_BEGIN` → `esp_ota_get_next_update_partition` + `esp_ota_begin`
   - `OTA_DATA` 512 B → `esp_ota_write`，每片回确认
   - `OTA_END` → `esp_ota_end` + `esp_ota_set_boot_partition` + 重启
   - 启动后 `esp_ota_mark_app_valid_cancel_rollback`
4. 失败回滚：`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`，新固件自检通过后标记有效。
5. `RADIO_CFG`：收到新信道后保存 NVS、`esp_wifi_set_channel`、清除并重建 peer，
   然后以加密心跳重试直到 bridge 确认。

**验收**

- 改波特率后立即生效，掉电保存。
- 1 MB 固件 OTA 完成，版本号变化，node_id/参数保留。
- OTA 中途断电：重启运行旧固件，可重新升级。
- 连续 3 次 OTA 成功。

---

## 4. 任务模型与内存

| 任务 | 核心 | 优先级 | 职责 |
|---|---|---|---|
| WiFi / ESP-NOW | core0 | SDK 默认 | 射频；回调只入队 |
| `espnow_rx` | core1 | 10 | 解析 WMP、分发 |
| `uart_tx` | core1 | 8 | 用户 UART 发送 |
| `uart_rx` | core1 | 9 | 用户 UART 接收 |
| `dap_task` | core1 | 12 | SWD 执行（最高） |
| `heartbeat_timer` | core0 | — | 500 ms 心跳 |

- SWD 固定 core1，WiFi 在 core0，避免射频中断打断位翻转。
- 每个任务栈：DAP 4 KB，其余 3 KB；总栈 < 20 KB。
- UART 环 2 KB × 2；DAP 重排缓冲 8 × 64 B。
- OTA 写 Flash 时暂停 SWD 与串口转发。

---

## 5. 风险

| 风险 | 影响 | 处置 |
|---|---|---|
| SWD 位翻转被中断打断 | ACK 错误/时序失败 | core1 绑核；位间允许停顿；必要时短临界区 |
| 用户 UART 溢出 | 丢数据 | 2 KB 环 + 丢弃计数；产品说明注明 |
| 重复 DAP 帧导致重复写 | 目标状态错误 | 子序号去重 + 按序执行 |
| OTA 写坏变砖 | 设备不可用 | 双槽 + 回滚 + CRC；升级前校验容量 |
| node_id 丢失 | 需重新配对 | NVS 持久化；恢复出厂流程明确 |
| 配对不加密被伪造 | 未授权绑定 | 记住首个 bridge MAC；绑定需用户触发 |
| 4 MHz 不稳定 | DAP 速度低 | 默认 1 MHz，4 MHz 作为可选上限 |
