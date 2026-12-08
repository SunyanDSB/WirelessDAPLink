# 协议定义（P0 定稿）

> 版本：v1.0（2026-12-03）
> 实现：`protocol/include/wl_wmp.h`（声明）、`protocol/src/wl_wmp.c`（实现）、
> `wl_types.h`、`wl_cfg.h`、`wl_dap.h`（DAP 子协议，P5 冻结）
> 详细逐字节布局、示例报文与解析规则见 [frame-protocol.md](frame-protocol.md)。
> 关联：[architecture.md](architecture.md)、[plan.md](plan.md)

P0 冻结三层协议：

| 层 | 谁 ↔ 谁 | 帧格式 | 字节序 |
|---|---|---|---|
| 配置口 | PC ↔ RP2040 | `AA 55 / CMD / SEQ / LEN / DATA / CRC16` | 大端 |
| WMP | RP2040 ↔ 无线模块 ↔ node | `A5 5A / VER / TYPE / SRC / DST / SEQ / LEN / PAYLOAD / CRC16` | 小端 |
| DAP 子协议 | PC ↔ node（经 WMP 载荷） | 会话号 + 子序号 + 标志 + CMSIS-DAP 报文 | 小端 |

> 配置口保持与 WirelessSerial 字节兼容；WMP 是新定义。两套不要混。

---

## 1. WMP 帧

```text
偏移  长度  字段
0     2     SYNC  = A5 5A
2     1     VER   = 0x01
3     1     TYPE
4     1     SRC
5     1     DST
6     2     SEQ   （小端）
8     2     LEN   （小端，载荷字节数）
10    LEN   PAYLOAD
10+LEN 2    CRC16 （小端）
```

| 项 | 值 |
|---|---|
| 帧头 | 10 B（不含载荷与 CRC） |
| CRC | CRC-16/CCITT-FALSE，多项式 `0x1021`，初值 `0xFFFF`，无反转、无末异或 |
| CRC 覆盖 | 从第一个 `A5` 到最后一个载荷字节 |
| 最大载荷 | 1024 B |
| 最大帧 | 1036 B |
| 版本 | `VER = 0x01` |

### 1.1 地址

| 地址 | 含义 |
|---|---|
| `0x00` | RP2040 |
| `0x01` | 无线模块（bridge） |
| `0x10 + node_id` | 节点，`node_id = 1..5` → `0x11..0x15` |
| `0xFE` | 广播 |

- 数据帧只带 node_id，**模块负责映射到物理地址**。
- 物理地址只在发现/绑定帧里出现，编码为 `len 1B + bytes[len]`，`len = 1..16`。
- 通道号不上帧，只存在于 RP2040 与模块的映射表。

### 1.2 解析规则

- 找 `A5 5A` 同步；`LEN > 1024` 视为坏帧。
- CRC 失败：丢弃 1 字节后重新找同步，不整段清空。
- 半包缓存；粘包逐帧返回。
- 解析器内部缓存 1036 B；一帧解出后载荷被复制到 `wl_frame_t.payload`，
  因此调用方可以安全地继续解析下一帧。

### 1.3 帧类型

| TYPE | 名称 | 方向 | 载荷 |
|---|---|---|---|
| `0x01` | `HELLO` / `HELLO_ACK` | RP2040 ↔ 模块 | `wl_hello_t`（14 B） |
| `0x02` | `HEARTBEAT` | 模块 ↔ 节点；RP2040 ↔ 模块 | 状态、队列水位 |
| `0x03` | `DISCOVER_REQ` | RP2040 → 模块 | 扫描时长 2B（ms，小端） |
| `0x04` | `DISCOVER_RPT` | 模块 → RP2040 | 见 1.5 |
| `0x05` | `BIND_REQ` / `BIND_RSP` | RP2040 ↔ 模块 | 通道 + 地址 / 状态 + node_id |
| `0x06` | `UNBIND_REQ` / `UNBIND_RSP` | RP2040 ↔ 模块 | 通道 / 状态 |
| `0x07` | `RADIO_CFG_REQ` / `RADIO_CFG_RSP` | RP2040 ↔ 模块 | TLV（profile 定义） |
| `0x10` | `SERIAL_DOWN` | RP2040 → 节点 | 裸字节 |
| `0x11` | `SERIAL_UP` | 节点 → RP2040 | 裸字节 |
| `0x12` | `SERIAL_MCAST` | RP2040 → 所有节点 | 裸字节（需 `BROADCAST`） |
| `0x13` | `TX_RESULT` | 模块 → RP2040 | 原帧 SEQ 2B + 状态 1B |
| `0x14` | `MODE_SET` / `MODE_ACK` | RP2040 ↔ 节点 | 模式 1B：0 正常 / 1 暂停 / 2 DAP |
| `0x20` | `DAP_DATA` | RP2040 ↔ 节点 | 会话 1B + 子序号 1B + 标志 1B + 报文 |
| `0x21` | `DAP_ACK` | 双向 | 会话 1B + 累计确认 1B |
| `0x22` | `DAP_CTL` | RP2040 ↔ 节点 | 动作 1B + 原因 1B |
| `0x30` | `NODE_EVENT` | 模块 → RP2040 | node_id + 状态 + RSSI + 丢弃计数 |
| `0x40` | `CFG_REQ` / `CFG_RSP` | RP2040 ↔ 节点 | 远端配置帧（沿用 03 文档第 4 节） |
| `0x50` | `OTA_*` | RP2040 → 节点 | 分片 |
| `0x7F` | `LOG` | 模块 / 节点 → RP2040 | 文本 |

> `0x00~0x0F` 是 RP2040 ↔ 模块的控制；`0x10` 以上是端到端消息。
> 请求/应答共用一个 TYPE，方向区分（`0x05`、`0x06`、`0x07`、`0x14`）。

### 1.4 HELLO

`HELLO` 与 `HELLO_ACK` 使用同一 14 字节载荷：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | `proto_ver`（WMP 版本，1） |
| 1 | 1 | `profile_id`（1 ESP-NOW 2.4G、2 ESP-NOW 5G、3 SLE、4 Wi-Fi） |
| 2 | 1 | `max_nodes` |
| 3 | 1 | `addr_len`（物理地址字节数，ESP-NOW 为 6） |
| 4 | 2 | `max_payload`（小端） |
| 6 | 2 | `link_timeout_ms`（小端） |
| 8 | 2 | `status_period_ms`（小端） |
| 10 | 4 | `caps`（小端） |

能力位：

| 位 | 名称 | 缺失时 |
|---|---|---|
| 0 | `BROADCAST` | 不支持组播 |
| 1 | `ENCRYPT` | 标「未加密」 |
| 2 | `RSSI` | RSSI 填 `0x7F` |
| 3 | `TX_RESULT` | 发送结果按「已提交」处理 |
| 4 | `NODE_OTA` | 只能 USB 升级节点 |
| 5 | `LINK_EVENT` | v1 要求必须有 |

RP2040 发出的 HELLO 只作握手应答，`profile_id` 与 `addr_len` 填 0，能力以模块的 HELLO 为准。

### 1.5 DISCOVER_RPT

```text
addr_len 1B | addr[addr_len] | rssi 1B（有符号） | flags 1B | name_len 1B | name[name_len]
```

- `flags` bit0：已绑定；bit1：最后一条。
- `name` 可省略（`name_len = 0`），最长 29 B。

### 1.6 TLV

`RADIO_CFG` 等使用 TLV：

```text
type 1B | len 1B | value[len]
```

- 参数 ID 与值格式由 profile 定义，RP2040 只透传。
- 解析遇到长度越界返回错误。

---

## 2. DAP 子协议

P5 冻结的第三层协议，定义在 `protocol/include/wl_dap.h`。CMSIS-DAP 报文本身
不解析，原样放在 WMP `DAP_DATA` 载荷里；方向由 WMP 的 `SRC`/`DST` 决定
（请求 `0x00 → node`，应答 `node → 0x00`）。

### 2.1 DAP_DATA（`0x20`）

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 会话号（1~255；0 保留为「无会话」） |
| 1 | 1 | 子序号（0~255，回绕） |
| 2 | 1 | 标志：bit0 FIRST、bit1 LAST，其余 0 |
| 3 | ≤64 | CMSIS-DAP 报文（不透明） |

- v1 不分片，标志位保留给将来；单包上限 67 B，远小于 WMP 的 1024 B。
- `ID_DAP_Info` 的 `PACKET_SIZE` 报 64（RP2040 全速 Bulk 的安全值）。

### 2.2 DAP_ACK（`0x21`）

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 会话号 |
| 1 | 1 | 累计确认到的子序号 |

- 语义：该子序号及之前的包都已处理；比较用 8 位序号算术
  （`wl_dap_seq_after()`），不是普通整数大小。
- 窗口深度为 1 时 ACK 只用于确认与超时判断，不承担滑动窗口。

### 2.3 DAP_CTL（`0x22`）

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 动作：0 START、1 STOP、2 START_ACK、3 START_FAIL、4 STOP_ACK |
| 1 | 1 | 原因（`wl_status_t`） |

原因取值约定：

| 原因 | 场景 |
|---|---|
| `WL_OK`（0） | 正常停止（主机释放） |
| `WL_ERR`（1） | 目标/SWD 故障（连续 FAULT、目标掉电） |
| `WL_ERR_STATE`（3） | 模块忙或状态不允许，`START_FAIL` |
| `WL_ERR_NOT_FOUND`（4） | 目标节点离线 |
| `WL_ERR_TIMEOUT`（5） | 启动超时、30 s 无报文 |

### 2.4 窗口与去重

| 参数 | 值 |
|---|---|
| 窗口深度 | 1（停等，最多一个未确认包） |
| 重传超时 | 50 ms（覆盖一次空口往返） |
| 最大重传 | 3 次；仍失败则结束会话 |
| 会话空闲超时 | 30 s |
| 会话号分配 | 每次 START 由 RP2040 递增分配，0 保留 |

- 重传沿用同一会话号与子序号。
- 接收方不得重复执行同一子序号：窗口深度为 1 时缓存上一包的响应，重复到达
  就重发缓存响应；没有可重发的响应则丢弃并回 `DAP_ACK`。
- 会话号变化表示旧会话作废，接收方清空缓存。

---

## 3. 配置口协议

帧格式沿用 WirelessSerial：

```text
偏移  长度  字段
0     2     AA 55
2     1     CMD
3     1     SEQ
4     2     LEN（大端，DATA 字节数）
6     LEN   DATA
6+LEN 2     CRC16（大端）
```

- CRC-16/CCITT-FALSE，覆盖 `AA` 到 DATA 末尾。
- `LEN ≤ 1024`；半包缓存、粘包拆分、CRC 失败后移一字节。
- 请求 `SEQ` 由 PC 递增；应答原样带回；主动上报用设备自己的计数。

### 3.1 命令

| 命令 | 值 | 方向 | 说明 |
|---|---|---|---|
| `GET_INFO` / `INFO_RSP` | `0x01` / `0x81` | 查询 / 应答 | INFO_RSP 10 B：7 B 旧字段 + 通道数、DAP 状态、DAP 通道 |
| `SCAN_START` | `0x02` | PC→设备 | 时长 2B，ms |
| `SCAN_RESULT` | `0x82` | 设备→PC | 见 WirelessSerial 03 |
| `BIND_CHANNEL` | `0x03` | PC→设备 | 通道 1B + MAC 6B |
| `UNBIND_CHANNEL` | `0x04` | PC→设备 | 通道 1B |
| `GET_STATUS` | `0x05` | PC→设备 | 通道 1B，0 = 全部 |
| `STATUS_RPT` | `0x85` | 设备→PC | 11 B，见 03 |
| `CFG_WRITE` | `0x06` | PC→设备 | 参数 ID 2B + 值 |
| `CFG_READ` / `CFG_READ_RSP` | `0x07` / `0x87` | 查询 / 应答 | 参数 ID 2B |
| `SERIAL_MCAST` | `0x08` | PC→设备 | 裸字节 |
| `RADIO_GET` / `RADIO_RSP` | `0x09` / `0x89` | 查询 / 应答 | profile TLV |
| `RADIO_SET` | `0x0A` | PC→设备 | profile TLV |
| `FACTORY_RESET` | `0x0B` | PC→设备 | 无 |
| `REBOOT` | `0x0C` | PC→设备 | 1B：0 立即 / 1 延迟 500 ms |
| `DAP_SELECT` | `0x0D` | PC→设备 | 通道 1B |
| `DAP_RELEASE` | `0x0E` | PC→设备 | 无 |
| `ACK` | `0x80` | 设备→PC | 状态 1B + 原命令 1B |
| `DAP_STATUS_RPT` | `0x8D` | 设备→PC | 状态 1B + 通道 1B + 原因 1B |
| `ERROR_RPT` | `0x8F` | 设备→PC | 错误码 1B |

ACK 状态：`0` 成功、`1` 失败、`3` 不允许。

### 3.2 参数 ID

`[4 位目标][12 位参数项]`：

| 目标 | 含义 |
|---|---|
| `0x0` | RP2040 自身 |
| `0x1` ~ `0x5` | 通道 1~5 的 node |
| `0xF` | 所有 node |

远端参数项：`0x0005` 波特率（4B）、`0x0006` 帧格式（1B）、`0x00FF` 提交。

---

## 4. 尺寸与边界

| 项 | 值 |
|---|---|
| WMP 最大载荷 | 1024 B |
| WMP 最大帧 | 1036 B |
| 配置口最大载荷 | 1024 B |
| `DAP_DATA` 最大载荷 | 67 B（3 B 头 + 64 B 报文） |
| DAP 包长 | 64 B（`ID_DAP_Info`） |
| 物理地址 | 1~16 B |
| 节点数 | 1~5 |
| `wl_frame_t` | 约 1036 B（含载荷副本） |
| `wl_parser_t` | 1036 B |

> 固件里不要把这些结构放在浅栈上；DAP 任务至少 4 KB 栈。

---

## 5. 与无线制式的关系

- WMP 不包含 ESP-NOW 的 peer、LMK、信道、广播细节；这些属于 profile（P3）。
- 模块负责把 WMP 语义映射到空口，RP2040 只依赖 `HELLO` 协商出的
  `max_payload`、`addr_len`、超时和能力位。
- 新增 profile 不修改本节定义的帧格式。
- bridge ↔ node 的空口控制帧（发现、配对、心跳）另有 `C3 3C` 封装，见
  [frame-protocol.md 第 11 节](frame-protocol.md#11-空口帧esp-now-profile)。数据面仍直接承载 WMP 帧。
