# 三份固件的执行计划（总览）

> 版本：v1.0（2026-12-01）
> 关联：[architecture.md](architecture.md)、[protocol.md](protocol.md)、[bringup.md](bringup.md)
>
> 已知未解决的问题记录在 [issues.md](issues.md)。
>
> 分设备闭环调试手册：[RP2040](debug-rp2040.md)、[bridge](debug-bridge.md)、[node](debug-node.md)。
>
> 本文件定义共享前置、阶段门禁、跨固件接口冻结点和全局前置条件。
> 三份固件各自的详细任务：
>
> - [RP2040 固件](plan-rp2040.md)
> - [bridge 固件](plan-bridge.md)
> - [node 固件](plan-node.md)

---

## 0. 计划的使用方式

> **范围假设**：本项目为个人开发，不追求商业化的密钥管理与满负荷认证。
> 产品密钥使用仓库内的开发占位值；验收规模按手头硬件裁量（有几块节点就测几块），
> 机制仍按最多 5 个节点实现。

- **阶段门禁**：每个阶段有明确的入口条件、产物和出口判据。出口判据未满足，不进入下一阶段。
- **任务可验收**：每条任务都对应一个可检查的产物（文件、命令输出、上板现象或测量值）。
- **接口冻结**：P0 冻结帧格式；P2 冻结 `HELLO` 能力集；P3 冻结数据面；P5 冻结 DAP 子协议。
  冻结后修改必须同时更新 `protocol.md` 与三份固件。
- **不做的事**：本计划不含上位机改造的详细任务（只在 P6 列交付点），也不含硬件设计。

---

## 1. 固件划分与依赖

| 固件 | 目录 | 职责 | 直接依赖 |
|---|---|---|---|
| **RP2040** | `firmware/rp2040` | USB 复合设备、配置口、绑定表、DAP 会话与窗口 | `protocol/`、Pico SDK 2.3.1、TinyUSB 0.18 |
| **bridge** | `firmware/esp-now-2.4G/bridge` | WMP 端点、ESP-NOW profile、路由 | `protocol/`、ESP-IDF 5.5.4 |
| **node** | `firmware/esp-now-2.4G/node` | ESP-NOW 端点、用户 UART、SWD/DAP 执行 | `protocol/`、ESP-IDF 5.5.4、目标板 |

依赖方向：

```
protocol/include
   ├── RP2040
   ├── bridge ──┐
   └── node  ───┘   （两者必须同版本联调）
```

### 1.1 开发语言

| 范围 | 语言 | 标准 | 理由 |
|---|---|---|---|
| `protocol/include` | **C** | C11 | 要被 arm-none-eabi GCC、xtensa-esp-elf GCC、主机 gcc 同时包含；C ABI 最稳；禁止依赖任何 SDK |
| RP2040 | **C** | C11 | TinyUSB 回调、USB 中断、Flash API、协议解析全是 C 边界 |
| bridge | **C** | C11 | 主体是 WiFi/ESP-NOW 回调、FreeRTOS 队列、路由表；ESP-IDF 示例均为 C |
| node | **C** | C11 | SWD 位翻转在 `IRAM_ATTR` 紧循环里；DAP 命令分发是查表/switch |

**v1 不引入 C++。** 三份固件统一 C11，避免两份工具链的 C++ 标准差异
（Pico SDK 默认 C++17，ESP-IDF 5.5 默认 `gnu++2b`）和 C++ 运行时开销。

如果 RP2040 应用层（`stream/`、`dap/`、`node/` 中的状态机与队列）后续出现明确的维护痛点，
允许**局部**使用 C++17，但必须同时满足：

1. 只限自包含模块，不跨 C 回调边界；
2. 编译选项显式加 `-fno-exceptions -fno-rtti`；
3. 不使用 `new/delete`、`<iostream>`、`<string>`、`<vector>`、`<functional>`；
4. 不使用非平凡全局构造，初始化走显式 `init()`；
5. `app_main`、ISR、TinyUSB/ESP-IDF 回调一律 `extern "C"`；
6. USB 回调、中断、协议编解码、SWD 时序保持 C；
7. **C++ 只允许出现在 RP2040**，bridge/node 保持 C，仓库不出现两套风格。

主机侧单测（`tests/protocol/`）用 C11，与固件同标准。

---

## 2. 阶段总表

| 阶段 | 主要产物 | 出口判据（必须全部满足） | 参考工作量 |
|---|---|---|---|
| **P0** 协议定稿 | `wl_wmp.h`、`wl_types.h`、`wl_cfg.h`、`tests/protocol` | 单测通过；三份固件引用同一份头文件 | 3~5 人日 |
| **P1** USB 复合设备 | RP2040 描述符、7 CDC、DAP WinUSB 接口 | 6 业务 COM + 日志 COM + CMSIS-DAP v2；拔插 20 次稳定 | 5~8 人日 |
| **P2** WMP + 假模块 | RP2040 UART/WMP、bridge UART/HELLO、`tools/fake_module.py` | 握手、能力协商、断线重连、扫描/绑定假流程通过 | 5~8 人日 |
| **P3** 单节点串口 | bridge ESP-NOW、node ESP-NOW/UART、RP2040 串口通路 | 1 节点 8 KB/s 回环 10 分钟无断链 | 12~18 人日 |
| **P3.5** SWD 引擎 | `wl_swd`、本地测试入口 | 目标板 IDCODE 正确，1 MHz 稳定 | 8~12 人日 |
| **P4** 绑定持久化与恢复 | 双槽绑定表、恢复路径、解绑/替换、可用节点数下的并发 | 复位 RP2040 或 bridge 后已绑定通道自动恢复；坏槽可回退；替换不残留 | 5~8 人日 |
| **P5** DAP | WinUSB 会话、窗口、DAP 转发、模式仲裁 | pyOCD 识别/读写/烧录；串口暂停恢复正确 | 14~20 人日 |
| **P6** 收尾 | 配置转发、节点 OTA、上位机适配 | 全流程走通；OTA 完成且不砖 | 10~14 人日 |

> 工作量为 1 名熟悉对应 SDK 的工程师的粗估，不含硬件设计、上位机重写与联调等待；
> P0 完成后按实际速度重新基线。P3 与 P3.5 可并行，因此总日历时间小于简单相加。

---

## 3. 共享前置：P0 协议定稿

### 3.1 入口条件

- `architecture.md` 第 7、8 节已评审通过。
- 入口检查：三份固件均可编译。

### 3.2 任务

| # | 任务 | 产物 | 验收 |
|---|---|---|---|
| 1 | 帧头与 CRC | `protocol/include/wl_wmp.h` | 组帧 → 拆帧往返一致；CRC 与已知向量一致 |
| 2 | 地址编码 | 同上 | `len + bytes` 支持 0~16 B；越界返回错误 |
| 3 | 能力位与 `HELLO` 结构 | `wl_wmp.h` | 字段长度与偏移固化，编译期断言 |
| 4 | 消息类型与状态码 | `protocol/include/wl_types.h` | 与架构第 8.4 节逐项对应 |
| 5 | 配置口命令与参数 ID | `protocol/include/wl_cfg.h` | 与 WirelessSerial 03 文档一致 |
| 6 | TLV 读写辅助 | `wl_wmp.h` | u8/u16/u32 读写边界测试 |
| 7 | 主机侧单测 | `tests/protocol/`、`tests/CMakeLists.txt` | `ctest` 全部通过 |

> 头文件只放声明与常量，实现统一放在 `protocol/src/wl_wmp.c`；三份固件都必须把
> 这个 `.c` 加进各自工程（RP2040 的 `add_executable`、ESP-IDF 的 `wl_protocol` 组件）。

### 3.3 必须固定的常量

| 项 | 值 |
|---|---|
| 帧同步字 | `A5 5A` |
| 帧头长度 | 10 B（不含载荷与 CRC） |
| CRC | CRC-16/CCITT，多项式 `0x1021`，初值 `0xFFFF` |
| UART 承载最大载荷 | 1024 B（串口帧策略上仍按 ≤512 B 发，控制单帧时延） |
| 配置口最大载荷 | 1024 B |
| 地址上限 | 16 B |
| 节点地址 | `0x10 + node_id`，node_id 1~5 |
| 广播地址 | `0xFE` |
| 模块地址 | `0x01` |
| RP2040 地址 | `0x00` |

### 3.4 出口判据

- `cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build --output-on-failure` 全绿。
- 头文件在 `-std=c11 -Wall -Wextra` 下零警告。
- `firmware/rp2040` 与两个 ESP-IDF 工程均能包含头文件并编译，且都编译了 `protocol/src/wl_wmp.c`。
- `wl_wmp.h` 中不含任何 Pico SDK / ESP-IDF 头文件。

---

## 4. 跨固件接口冻结点

| 冻结点 | 时点 | 内容 | 变更代价 |
|---|---|---|---|
| F1 帧格式 | P0 结束 | 帧头、地址、CRC、类型表 | 三份固件同时改 |
| F2 能力集 | P2 结束 | `HELLO` 字段、能力位、`max_payload` | 三份固件同时改 |
| F3 数据面 | P3 结束 | `SERIAL_*`、`NODE_EVENT`、心跳语义 | RP2040 + bridge + node |
| F4 DAP 子协议 | P5 开始前 | `DAP_DATA/ACK/CTL`、窗口参数、去重规则 | RP2040 + node |
| F5 配置/OTA | P6 开始前 | `CFG_*`、`OTA_*` 帧格式 | 三份固件 + 上位机 |

> 冻结不是禁止修改，而是要求修改走「先改 `protocol.md` 与头文件，再改实现，最后三份一起回归」。

---

## 5. 并行与关键路径

```
P0 ──┬── P1 ── P2 ──────────────── P4 ── P5 ── P6
     │                              ▲
     ├── P3 bridge ─────────────────┤
     ├── P3 node ───────────────────┘
     └── P3.5 SWD ──────────────────► P5
```

- **P0 是唯一硬前置**：所有固件都引用它。
- **P1 与 P2 串行**，但可与 P3 的 bridge/node 开发并行（不同人员/分支）。
- **P3 的 bridge 与 node 必须同版本联调**，不能只做一端。
- **P3.5 与 P3 并行**，只需要目标板和本地测试入口。
- **P5 依赖 P3.5 与 P4**：SWD 不通或 5 节点不稳时，DAP 无法验收。
- 关键路径：P0 → P3 → P4 → P5 → P6。

---

## 6. 全局前置条件（未满足则对应阶段不能开工）

| # | 前置条件 | 需要谁 | 影响阶段 |
|---|---|---|---|
| 1 | **硬件引脚表**：RP2040↔bridge UART 四线、控制线；node 的用户 UART、SWD、复位、LED；USB 口 | 硬件 | P1/P3/P3.5 |
| 2 | **VID/PID**：开发期可用 pid.codes 分配的 ID，量产前申请正式 ID | 产品 | P1 |
| 3 | **产品密钥**：编译期常量，三份固件一致；轮换策略 | 产品/安全 | P3 |
| 4 | **Flash 容量**：RP2040 ≥ 2 MB；node 模块 ≥ 4 MB（双 OTA 槽） | 硬件 | P4/P6 |
| 5 | **SWD 测试目标板**：至少一块可用 SWD 连接、可反复烧写的板子 | 硬件 | P3.5 |
| 6 | **逻辑分析仪**：用于 SWD 时序与 UART 波形验证 | 测试 | P3.5 |
| 7 | **ESP32-S3 开发板** 3 块（bridge 1、node 2） | 硬件 | P2/P3 |
| 8 | **Windows 10/11 测试机**：驱动缓存可清理 | 测试 | P1/P5 |

引脚约束（写引脚表时必须遵守）：

- ESP32-S3：避开 GPIO19/20（USB）、26~32（Flash/PSRAM）、0/3/45/46（strapping）。
- RP2040：UART0 留给调试日志，WMP 用 UART1；USB 为固定引脚。
- 用户 UART 与 SWD 不得复用同一引脚；SWD 的 `nRESET` 建议保留。

---

## 7. 共同规则

1. 每个阶段结束，三份固件均能编译，命令与产物：
   - `cmake --build firmware/rp2040/build`
   - `idf.py -B /home/dai/build/wl_bridge build`
   - `idf.py -B /home/dai/build/wl_node build`
2. 新增协议字段/命令先改 `protocol/include` 与 `protocol.md`。
3. 上板项写入 `bringup.md`：日期、固件版本、现象、数值、结论。
4. 与架构不一致的实现必须回写 `architecture.md`，不允许「代码与文档不一致」。
5. 提交前经用户确认（本仓库约定：不自动提交）。
6. 每个阶段至少一次「拔插/复位/断线」负向测试，不能只测正常路径。

---

## 8. 测试与工具

| 工具 | 归属阶段 | 作用 | 验收方式 |
|---|---|---|---|
| `tests/protocol/` | P0 | 帧编解码、CRC、边界 | `ctest` |
| `tools/fake_module.py` | P2 | PC 模拟无线模块，可注入丢包/延迟/断线 | 脚本自动跑 |
| `tools/wmp_selftest.py` | P2 | 1000 帧压测与重连 | 退出码 0 |
| `tools/usb_check.py` | P1 | 枚举 6 CDC + CMSIS-DAP 接口 | 输出接口清单 |
| `tools/flash_rp2040.ps1` | P1 | 1200-baud 复位 + 复制 UF2 | 不按按键完成烧录 |
| `tools/loopback.py` | P3 | 单路大数据回环与丢包计数 | 字节一致/计数正确 |
| `tests/usb/test_p3_single.py` | P3 | 单节点验收：上线、回环、丢弃计数 | 退出码 0 |
| `tests/usb/test_5ch.py` | P1 | 5 路 USB 并发回环 | 字节一致 |
| `tools/stress_5ch.py` | P4 | 5 路无线并发压力（待建） | 10 分钟无断链 |
| `tools/dap_bench.py` | P5 | DAP 往返时延、包长、烧录耗时 | 写入 `bringup.md` |
| `tools/remote_cfg.py` | P6 | 远端参数读写 | 参数生效并掉电保存 |

---

## 9. 阶段门禁之外的三项决策

| 决策点 | 时点 | 判据 | 不通过时的动作 |
|---|---|---|---|
| D1 USB 形态 | P1 结束 | 6 CDC + WinUSB 稳定枚举 | 回退为「配置口 HID」并调整上位机（架构 5.3 已留口） |
| D2 SWD 可达性 | P3.5 结束 | 1 MHz 下连续读 1 MB 无错 | 降到 500 kHz 评估；仍不达标则重新评估 node 主控 |
| D3 DAP 可用性 | P5 结束 | RTT ≤ 15 ms，256 KB 烧录 ≤ 40 s | 记录实测；后续用 SLE / 5 GHz profile 改善（超出 v1 范围） |
