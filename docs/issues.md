# 问题记录

> 记录已知但未解决的问题。每条包含现象、证据、根因分析、临时处置和重做要求。
> 解决后把状态改为「已解决」，并保留结论供后续参考。

| ID | 标题 | 状态 | 影响阶段 |
|---|---|---|---|
| ISSUE-001 | bridge 多节点发送调度 | 未解决（已回退为直发） | P4 / P5 |
| ISSUE-002 | Keil 经无线 DAP(v2) 擦除失败 | 已解决（match 响应语义） | P5 |
| ISSUE-003 | node DAP 与 CMSIS-DAP 规范的剩余偏差 | 未解决（不影响 Keil） | P5 |

---

## ISSUE-001：bridge 多节点发送调度

- **首次记录**：2026-12-06
- **状态**：未解决。队列 + 轮转调度在实物上不稳定，已回退为「互斥 + 停等直发」。
- **影响**：多节点并发时没有公平性与每节点限速；一路饱和会拖慢其他通道和心跳。
- **相关代码**：`firmware/esp-now-2.4G/bridge/main/net/route.c`、`main/link/wmp.c`、
  `main/radio/radio.c`、`main/net/liveness.c`
- **相关文档**：`plan-bridge.md` P4、`bringup.md` 3.6

### 1. 现象

尝试实现「每节点队列 + 轮转发送」后，单节点测试即出现：

- 8 KB/s 传输出现丢帧，首个不一致位置在 576 / 2880 字节附近；
- bridge 日志 `queue_drop` 从 12 涨到 180~343（每节点队列 8~24 帧）；
- 调度吞吐只有 ~28 帧/秒（约 14 KB/s），远低于设计值；
- 出现 `task_wdt`：IDLE1 5 秒未运行，触发任务看门狗；
- 一次 `***ERROR*** A stack overflow in task uart_rx`，设备重启；
- 日志出现 `ESPNOW: Peer exists. Please call esp_now_mod_peer()`。

### 2. 当时的实现

- 每节点环形队列（8 帧，后改 24 帧，每帧 ≤524 B）；
- 独立 `route` 任务：轮转 1..5 号节点，每节点每轮发 1 帧；
- 按 `CONFIG_WL_NODE_UART_BAUD` 计算帧间隔（512 B @ 115200 ≈ 44 ms，加 25% 余量）；
- 发送使用 `radio_prepare_send → radio_send_wait(NO_MEM 重试) → radio_wait_send(20 ms)`；
- 队列满时先丢帧，后改为阻塞 100 ms 做背压。

### 3. 证据与测量

| 观测 | 数值 |
|---|---|
| 调度任务实际发送速率 | 832 帧 / ~30 s ≈ 28 帧/s ≈ 14 KB/s |
| 每帧耗时 | 约 35 ms（完成回调等待 20 ms + 1 tick 延迟 10 ms + 发送约 6 ms） |
| 队列堆积 | `queue_drop` 12 → 180 → 343（队列 8 → 24 帧） |
| 接收端 | 64 KB 测试收到 43~54 KB，部分帧整帧丢失（计数 256 B 一跳） |
| 阻塞背压版本 | `uart_rx` 任务栈溢出重启 |

### 4. 根因分析

1. **队列切断了端到端背压**
   直发模型里，任一段满都会沿 CDC 环 → WMP 队列 → UART 流控一路顶回 PC。
   加队列后 bridge 成为蓄水池，RP2040 可全速灌入，队列满只能丢。

2. **节点 UART 阻塞传导**
   节点在 `uart_write_bytes` 里等待 TX 环时阻塞 ESP-NOW 接收回调，
   bridge 发送完成回调随之超时；bridge 又不知道节点真实 UART 速率，只能按配置限速。

3. **ESP-IDF 定时粒度与完成等待**
   `vTaskDelay(1)` 在 100 Hz tick 下是 10 ms；完成回调等待经常满 20 ms，
   单帧实际 30~35 ms，调度器本身达不到目标速率。

4. **任务与栈模型**
   - 调度任务不主动让出 CPU 导致 IDLE1 看门狗；
   - 把背压阻塞放进 `uart_rx` 任务，4 KB 栈不够（内含 1 KB 组帧缓冲）。

### 5. 临时处置（当前代码）

- 删除每节点队列与调度任务，恢复 `route_send_serial()` 直发：
  `radio_begin_send()` → `prepare` → `esp_now_send`（NO_MEM 重试）→ 等完成 → `end`。
- 所有发送（串口帧、节点心跳）经同一互斥量串行，顺序由 RP2040 轮询 5 路通道决定。
- `plan-bridge.md` 与 `bringup.md` 已记录该限制。

回退后实测（节点 UART 921600）：

| 速率 | 结果 |
|---|---|
| 8 KB/s | 65536/65536，字节一致 |
| 20 KB/s | 65536/65536 |
| 40 KB/s | 65536/65536 |
| 60 KB/s | 65536/65536 |

### 6. 重做要求

1. **队列满时不阻塞接收任务**：用 UART 硬件流控（RTS）直接背压 RP2040，
   接收任务只做入队或返回忙。
2. **节点 UART 阻塞下沉**：节点的用户 UART 发送放到独立任务，ESP-NOW 回调只入队。
3. **微秒级调度**：用 `esp_timer` 或 `esp_timer_get_time()` 做发送节拍，不用 `vTaskDelay` 的 10 ms 粒度。
4. **每节点限速可配置**：按节点 UART 实际波特率整形；未知时回退到保守值。
5. **心跳与数据分离**：心跳走独立高优先级路径或插入轮转间隙，保证 500 ms 周期。
6. **DAP 优先级**（P5 预留）：高优先级队列，串口帧让路。
7. **可观测性**：上报每节点队列深度与丢弃计数（可并入 `CH_STATUS_RPT`）。

### 7. 验收判据（需要 ≥3 块节点）

- 一路 8 KB/s 满载时，其余节点心跳保持 500 ms ±50 ms；
- 任意单路 10 分钟无丢帧，`queue_drop` 为 0；
- 同时 3 路收发，逐字节一致；
- 看门狗 24 小时不触发；无栈溢出。

### 8. 结论

在 1~2 个节点、每路 ≤8 KB/s 的场景下直发模型够用且不丢数据，暂不重做。
等节点数量增加或 P5 需要 DAP 抢占时，按第 6 节要求重新实现并重新打开本条。

---

## ISSUE-002：Keil 经无线 DAP(v2) 擦除失败

- **首次记录**：2026-12-09
- **状态**：已解决（2026-12-10）。根因是 `DAP_Transfer` 的 value-match 响应与 CMSIS-DAP 不符。
- **影响**：µVision 无法通过无线探针烧录，日常烧录需改用 pyOCD。
- **相关代码**：`firmware/esp-now-2.4G/node/main/dap/dap_cmd.c`
- **相关文档**：`docs/bringup.md` 调试验收一节

### 1. 现象

µVision（5.24a 与 5.43.1 均复现）选择无线探针后烧录失败：

- `Erase Failed!` / `Full Chip Erase Failed!`（F103C8 与 F429IGT6 相同）；
- 偶发 `RDDI-DAP Error: Target DLL has been cancelled`；
- 目标选择、SWD 连接、器件包（STM32F1xx_DFP / STM32F4xx_DFP 3.1.1）均正常。

### 2. 证据

| 观测 | 结果 |
|---|---|
| 算法镜像 | 目标 SRAM 内容与 FLM 文件逐字节一致（296 B 比对 0 差异） |
| 寄存器设置 | Keil 通过 AP bank1 的 BD0/BD1/BD2（DHCSR/DCRSR/DCRDR）写入 R0–R3、R9、SP、LR、PC、xPSR |
| 算法调用 | **只调用 `Init`，随后直接调用 `UnInit`**；F103：0x20000039 / 0x2000006B；F429：0x20000055 / 0x20000087（由 FLM 反汇编符号确认） |
| 擦除函数 | `EraseChip` / `EraseSector` / `ProgramPage` **从未被调用**（两种擦除模式、菜单擦除均相同） |
| 返回值 | Keil 读回 `Init` 的 R0 = 0（成功） |
| 传输错误 | 全程 0 次 transfer 失败 |
| 独立复现 | 用同一份 FLM 按 AN334 流程直接执行：`Init` 返回 0，`EraseSector` 返回 0 且真实擦除了页 |
| pyOCD | F103 与 F429 的擦除/编程/校验全部正常（1 MHz 与 6 MHz） |

### 3. 根因分析

Keil 在「Init 成功」与「调用擦除」之间自行放弃，该决策依据不体现在 DAP 报文上。
排查过程中修正的探针侧缺陷（状态映射、match posted 语义、match mask、陈旧读排空、
banked 读链式、match 响应的数据与计数语义）把失败点从 `RDDI-DAP Error` 推进到
「Init 后直接 UnInit」，但未能闭环。

2026-12-10 按 CMSIS-DAP v2.1.1 与 DAPLink `DAP.c` 逐命令审计，并用 `build/` 下
Keil 抓包核对实际命令集合：Keil 只发 Info/Connect/HostStatus/SWJ_Clock/
TransferConfigure/SWD_Configure/SWJ_Sequence/SWJ_Pins/Transfer/TransferBlock/
WriteABORT/Disconnect，**从不发** ExecuteCommands(0x7F)、SWD_Sequence(0x1D)、
ResetTarget(0x0A)、Delay(0x09)，因此这几条的实现偏差与本问题无关。
仍存疑的可达偏差：match 掩码比较方式（本实现两侧都掩）、`DAP_Info` 的 ID 编号
（0x05–0x08 未实现、0x09 回的是厂商名而非固件版本）、`DAP_SWJ_Pins` 只回 nRESET
一位且未按规范回全部引脚、每次 AP 写前后各插一次 DP CTRL/STAT 读。

缺少可用的对照：本机唯一的真实 DAPLink 为 v1(HID) 固件，其 mbed 复合驱动在 Windows 11
上 `DriverEntry` 失败（problem 0xc0e90002），无法做参考报文比对。

### 4. 临时处置

- 烧录统一使用 pyOCD（`pyocd flash --target <part>`）；
- Keil 仅用于编译与代码浏览。

### 5. 下一步

1. 用一台能正常工作的 CMSIS-DAP v2 探针抓取 Keil 的报文，与无线探针逐字节对照；
2. 或安装 USBPcap 做 USB 层抓包，确认 Keil 读取的每个响应；
3. 若两者都不可得，评估在 v1（HID）通道上实现 CMSIS-DAP 兼容接口。

### 6. 结论（已解决）

**根因**：`DAP_Transfer` 里 value-match 读的响应写错了。CMSIS-DAP 规定 match 读
「no data is sent for other operations」，且匹配失败时不计入 Transfer Count；
实现里每个 match 读多发 1 个数据字节，匹配失败时还把它计入计数。

Keil 的 Target DLL 在 `Init` 之后用 match 读轮询目标状态，它按自己发出的请求计算
期望的响应长度并校验。多出来的字节和错误的总数让它认为这一包传输不可信，
于是在 `Init` 返回成功之后直接放弃、转去调用 `UnInit`——这正是「从未调用
`EraseChip`/`EraseSector`」的来源。

**修正**：`dap_cmd.c` 的 match 分支不再写数据字节，匹配失败时 `break` 且不 `done++`；
响应空间检查也不再为 match 预留字节。测试 `tests/usb/test_p5_dap_node.py` 的
`transfer match hit/miss` 断言同步改为 `05 01 01` / `05 00 11`。

**验证**：µVision 5.43.1 经无线探针烧录 STM32F429IGT6 成功；
回读 `0x08000000 = 0x20000660`、`0x08000004 = 0x080000C5`，与工程镜像的向量表一致。

**排查中排除的项**（有抓包依据，不要再往这些方向查）：Keil 从不发送
`DAP_ExecuteCommands(0x7F)`、`DAP_SWD_Sequence(0x1D)`、`DAP_ResetTarget(0x0A)`、
`DAP_Delay(0x09)`，这几条命令的实现偏差与本问题无关。

**遗留**：`DAP_Info` 的 ID 编号（0x05–0x08 未实现、0x09 回的是厂商名而非固件版本、
字符串 Len 不含 `\0`）和 `DAP_SWJ_Pins` 只回 nRESET 一位，与规范仍不符，
本次未修改，另开条目跟踪。

---

## ISSUE-003：node DAP 与 CMSIS-DAP 规范的剩余偏差

- **首次记录**：2026-12-10
- **状态**：未解决。Keil 实测已不受影响，但实现与 CMSIS-DAP v2.1.1 不一致。
- **影响**：可能影响 Keil 之外的主机（严格校验响应长度或 ID 的客户端）。
- **相关代码**：`firmware/esp-now-2.4G/node/main/dap/dap_cmd.c`
- **依据**：CMSIS-DAP v2.1.1 规范（`DAP_Info` / `DAP_SWJ_Pins` /
  `DAP_ExecuteCommands` / `DAP_SWD_Sequence` / `DAP_SWD_Configure` 各页）。

### 1. 待修项

1. **`DAP_Info` ID 编号错**。规范：
   0x05 Target Device Vendor、0x06 Target Device Name、0x07 Target Board Vendor、
   0x08 Target Board Name、0x09 Product Firmware Version。
   实现把 0x09–0x0C 当作设备/板信息，结果是 0x05–0x08 一律回 Len=0、
   0x09 回 `"Espressif"`（主机期望固件版本）、0x0A–0x0C 对未定义 ID 返回了字符串。
2. **字符串 Len 不含 `\0`**。规范要求 Len 包含终止符，参考实现用 `sizeof()`。
3. **`DAP_Info(0x04)` 回 `"1.0.0"`**。规范里 0x04 是 CMSIS-DAP 协议版本（如 `"2.1.0"`），
   不是产品固件版本。
4. **`DAP_SWJ_Pins` 只回 nRESET 一位**。规范要求回 SWCLK/SWDIO/TDO/nTRST/nRESET
   全部引脚状态；`Pin Wait` 也应按规范轮询到引脚到位，而不是固定延时。
5. **未触发但确认不符**：
   - `DAP_ExecuteCommands` 响应里多写了长度字节（规范与参考实现都只有 `[cmd][payload]`）；
   - `DAP_SWD_Sequence` 用 bit6 判输入输出（规范是 bit7）、位宽按 `(info & 0x3F) + 1`
     计算（规范是 1..64，64 编码为 0）；
   - `DAP_SWD_Configure` 只映射成 turnaround 1/2（规范是 `(value & 3) + 1`，即 1..4，
     并含 DataPhase 位）。

### 2. 现状说明

上述偏差在抓包中均未影响 µVision 的烧录流程：Keil 不发送 0x7F / 0x1D，
`SWJ_Pins` 的返回值也未参与它的擦除决策。因此本条不阻塞 P5，按优先级排在功能开发之后。
