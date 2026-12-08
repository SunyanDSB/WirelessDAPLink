# 帧协议详解

> 版本：v1.0（2026-12-03）
> 配套文档：[protocol.md](protocol.md)（规范摘要）、[architecture.md](architecture.md)
> 实现：`protocol/include/wl_wmp.h`、`protocol/src/wl_wmp.c`、`wl_types.h`、`wl_cfg.h`

本文是帧协议的**详细参考**：逐字节布局、字段语义、示例报文、解析规则和测试向量。
规范摘要以 [protocol.md](protocol.md) 为准，代码以 `protocol/` 为准；三者不一致时先改代码和
`protocol.md`，再同步本文。

---

## 1. 两套帧

系统里有两套独立的帧格式，**不共用同一个解析器**：

| | WMP | 配置口 |
|---|---|---|
| 链路 | RP2040 ↔ 无线模块 ↔ node | PC ↔ RP2040（USB CDC） |
| 同步字 | `A5 5A` | `AA 55` |
| 长度字段 | 小端 | **大端** |
| CRC | 小端 | **大端** |
| 最大载荷 | 1024 B | 1024 B |
| 用途 | 串口、DAP、节点管理、无线参数 | 扫描、绑定、状态、远端参数 |

配置帧在 WMP 上转发时，是作为 `CFG` 消息的**载荷**整体携带的，不是拆开重排。

---

## 2. WMP 帧

### 2.1 逐字节布局

```text
偏移   长度   字段     说明
0      2      SYNC     A5 5A
2      1      VER      协议版本，当前 0x01
3      1      TYPE     消息类型，见第 3 节
4      1      SRC      源地址
5      1      DST      目的地址
6      2      SEQ      序号，小端
8      2      LEN      载荷长度，小端，0..1024
10     LEN    PAYLOAD  载荷
10+LEN 2      CRC16    CRC，小端
```

总长 = `10 + LEN + 2`，最大 **1036 B**。

### 2.2 同步字

`A5 5A` 的选择理由：

- 不是 `00`/`FF` 这类空闲/擦除值；
- 与配置口的 `AA 55` 区分开；
- 两字节互补（`A5 ^ 5A = FF`），便于快速校验；
- 位模式跳变多，逻辑分析仪上容易辨认。

同步字只负责“找到帧边界”，**不负责纠错**；误同步由 `LEN` 上限和 CRC 兜底。

### 2.3 VER

- 当前固定 `0x01`。
- 只有**帧头布局**或 CRC 规则变化时才升版本；新增 TYPE、新增 TLV 不升。
- 解析器不拒绝未知 VER，由上层决定是否接受；v1 建议只接受 `0x01`。

### 2.4 TYPE

见第 3 节。约定：

- `0x00~0x0F`：RP2040 ↔ 无线模块的控制；
- `0x10~0x2F`：端到端数据（串口、DAP、模式）；
- `0x30~0x3F`：节点事件；
- `0x40~0x5F`：配置与 OTA；
- `0x7F`：调试日志。

请求/应答共用同一个 TYPE 的（`0x05`、`0x06`、`0x07`、`0x14`），用方向区分。

### 2.5 SRC / DST

| 值 | 含义 |
|---|---|
| `0x00` | RP2040 |
| `0x01` | 无线模块（bridge） |
| `0x10 + node_id` | 节点，`node_id = 1..5` → `0x11..0x15` |
| `0xFE` | 广播 |

规则：

- 数据帧只带 node_id；模块负责把它映射到物理地址。
- 通道号不上帧，只存在于 RP2040 与模块的映射表。
- 广播只用于不重要的批量下发；需要确认的消息一律单播。

### 2.6 SEQ

- 每个发送方向独立递增，2 字节、回绕。
- 用途：应答匹配、DAP 子协议排序、调试追踪。
- **串口数据不做端到端重传**，所以 SEQ 回绕不会导致数据错误，只是日志里可能出现重复序号。
- 配置口有自己的 `SEQ`（1 字节），与 WMP 的 `SEQ` 无关。

### 2.7 LEN

- 只计 PAYLOAD，不含帧头和 CRC。
- 上限 1024；`LEN > 1024` 直接判为坏帧。
- 解析器在收到前 10 字节后就能读到 LEN，并据此等待整帧。

### 2.8 PAYLOAD

- 0 字节合法（例如心跳、DISCOVER_REQ 之外的占位）。
- 可以包含 `A5 5A`，解析器按 LEN 切分，不会在载荷里找同步。
- 热路径（串口）直接放裸字节，不再套一层 TLV。

### 2.9 CRC

| 参数 | 值 |
|---|---|
| 算法 | CRC-16/CCITT-FALSE |
| 多项式 | `0x1021` |
| 初值 | `0xFFFF` |
| 输入/输出反转 | 否 |
| 末异或 | `0x0000` |
| 覆盖范围 | 从第一个 `A5` 到最后一个 PAYLOAD 字节 |
| 在线格式 | 小端 |
| 校验值（"123456789"） | `0x29B1` |

参考实现：

```c
uint16_t wl_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : (crc << 1);
        }
    }
    return crc;
}
```

### 2.10 帧示例

**HELLO（模块 → RP2040）**

```text
A5 5A 01 01 01 00 01 00 0E 00 | 01 01 05 06 00 04 DC 05 E8 03 27 00 00 00 | 6E 24
```

| 字段 | 值 |
|---|---|
| VER / TYPE | 1 / `0x01` |
| SRC / DST | `0x01` 模块 / `0x00` RP2040 |
| SEQ | 1 |
| LEN | 14 |
| payload | proto=1、profile=1（ESP-NOW 2.4G）、max_nodes=5、addr_len=6、max_payload=1024、link_timeout=1500、status_period=1000、caps=`0x27` |
| CRC | `0x246E` |

**SERIAL_DOWN（RP2040 → 节点 1，载荷 "hello"）**

```text
A5 5A 01 10 00 11 34 12 05 00 | 68 65 6C 6C 6F | B0 AB
```

CRC 为 `0xABB0`。

**RADIO_CFG（RP2040 → 模块，TLV）**

```text
A5 5A 01 07 00 01 03 00 06 00 | 01 01 06 02 01 01 | BA DF
```

payload 两个 TLV：

- `01 01 06`：参数 `0x01`（信道）= 6
- `02 01 01`：参数 `0x02`（速率档）= 1

**DAP_DATA（RP2040 → 节点 1）**

```text
A5 5A 01 20 00 11 02 00 05 00 | 01 00 00 02 00 | 89 E1
```

payload：会话 1、子序号 0、标志 0、DAP 报文 `02 00`（`DAP_Connect`，SWD）。

---

## 3. 消息目录

### 3.1 HELLO / HELLO_ACK（`0x01`）

14 字节定长：

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 1 | `proto_ver` | WMP 版本，1 |
| 1 | 1 | `profile_id` | 1 ESP-NOW 2.4G、2 ESP-NOW 5G、3 SLE、4 Wi-Fi |
| 2 | 1 | `max_nodes` | 模块支持的最大节点数 |
| 3 | 1 | `addr_len` | 物理地址字节数；ESP-NOW 为 6 |
| 4 | 2 | `max_payload` | 小端 |
| 6 | 2 | `link_timeout_ms` | 小端 |
| 8 | 2 | `status_period_ms` | 小端 |
| 10 | 4 | `caps` | 小端，位定义见 3.1.1 |

解码方接受 `LEN >= 14`，忽略尾部；当前编码固定 14。

RP2040 发出的 `HELLO` 仅作握手：`profile_id` 与 `addr_len` 填 `0`，能力一律以模块的
`HELLO` 为准；模块解码时不得用这两个字段判断对端。

#### 3.1.1 能力位

| 位 | 名称 | 含义 | 缺失时 |
|---|---|---|---|
| 0 | `BROADCAST` | 支持一发多收 | 不支持组播 |
| 1 | `ENCRYPT` | 空口加密 | 标「未加密」 |
| 2 | `RSSI` | 可提供信号强度 | RSSI 填 `0x7F` |
| 3 | `TX_RESULT` | 每帧回报发送结果 | 按「已提交」处理 |
| 4 | `NODE_OTA` | 支持空口升级节点 | 节点只能 USB 升级 |
| 5 | `LINK_EVENT` | 上报在线/离线 | v1 要求必须有 |

### 3.2 HEARTBEAT（`0x02`）

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 1 | `state` | 0 正常、1 忙、2 降级 |
| 1 | 1 | `queue_pct` | 发送队列水位百分比 |
| 2 | 1 | `rssi` | 有符号 dBm；无效填 `0x7F` |
| 3 | 1 | 保留 | 填 0 |

- 模块 → RP2040：每 `status_period_ms` 一次。
- 节点 → 模块：v1 profile 用 500 ms。
- RP2040 超过 `max(link_timeout_ms, 1.5 × status_period_ms)`（默认 1.5 s）未收到任何模块帧即视为丢失。

### 3.3 DISCOVER_REQ / DISCOVER_RPT（`0x03` / `0x04`）

`DISCOVER_REQ`（2 B）：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 2 | 扫描时长 ms，小端 |

`DISCOVER_RPT`：

```text
addr_len 1B | addr[addr_len] | rssi 1B | flags 1B | name_len 1B | name[name_len]
```

| 字段 | 说明 |
|---|---|
| `addr_len` | 1..16 |
| `rssi` | 有符号 dBm |
| `flags` | bit0 已绑定；bit1 最后一条 |
| `name_len` | 0..29，0 表示无名称 |

### 3.4 BIND / UNBIND（`0x05` / `0x06`）

`BIND_REQ`：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 通道 1..5 |
| 1 | 1 | `addr_len` |
| 2 | `addr_len` | 物理地址 |
| 2+`addr_len` | 1 | 标志（可省略，缺省 0）：bit0 `RESTORE`，恢复已有绑定、不重新配对 |

`BIND_RSP`：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 状态（`wl_status_t`） |
| 1 | 1 | node_id（成功时有效） |

`UNBIND_REQ`：通道 1 B。`UNBIND_RSP`：状态 1 B。

### 3.5 RADIO_CFG（`0x07`）

载荷是一个或多个 TLV，参数 ID 由 profile 定义。RP2040 只透传，不解释。

### 3.6 串口（`0x10` / `0x11` / `0x12`）

- 载荷是裸字节，不分帧、不转义。
- 建议每帧 ≤512 B（策略），上限 1024 B。
- 串口是尽力而为：队列满丢弃并计数，不重传。

### 3.7 TX_RESULT（`0x13`）

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 2 | 原帧 SEQ，小端 |
| 2 | 1 | 0 成功、1 失败 |

v1 的 ESP-NOW profile 不提供此能力，`caps` 不置位。

### 3.8 MODE_SET / MODE_ACK（`0x14`）

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 模式：0 正常、1 暂停串口、2 DAP |

`MODE_ACK` 回同样的模式 + 状态：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 模式回显 |
| 1 | 1 | 状态 |

### 3.9 DAP（`0x20` / `0x21` / `0x22`）

`DAP_DATA`：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 会话号 |
| 1 | 1 | 子序号（0..255，回绕） |
| 2 | 1 | 标志：bit0 FIRST、bit1 LAST，其余 0 |
| 3 | 剩余 | CMSIS-DAP 报文（不透明） |

`DAP_ACK`：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 会话号 |
| 1 | 1 | 累计确认到的子序号 |

`DAP_CTL`：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | 动作：0 START、1 STOP、2 START_ACK、3 START_FAIL、4 STOP_ACK |
| 1 | 1 | 原因（`wl_status_t`） |

v1 窗口深度为 1（停等）：重传超时 50 ms、最多重传 3 次、会话空闲 30 s。
重传沿用同一会话号与子序号，接收方必须幂等（重发缓存响应，不再执行）。
`DAP_DATA` 携带的 CMSIS-DAP 报文最大 64 B（总载荷 67 B）。字段保留给将来分片。
细节见 [protocol.md 第 2 节](protocol.md)。

### 3.10 NODE_EVENT（`0x30`）

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 1 | node_id |
| 1 | 1 | 事件：0 离线、1 在线、2 状态更新 |
| 2 | 1 | RSSI（有符号；无效 `0x7F`） |
| 3 | 2 | 丢弃计数，小端 |

### 3.11 CFG（`0x40`）

载荷是一个完整的配置口帧（从 `AA` 到 CRC），DATA ≤64 B。
节点用配置口相同的解析规则处理，长度和 CRC 都是大端。

### 3.12 OTA（`0x50`）与 LOG（`0x7F`）

- OTA：P6 定稿；当前只保留 TYPE，不定义载荷。
- LOG：UTF-8 文本，无 NUL 结尾，仅调试构建使用。

---

## 4. TLV

### 4.1 格式

```text
type 1B | len 1B | value[len]
```

- `len = 0` 合法，`value` 可省略。
- 一个载荷可以放多个 TLV，顺序无关。
- 单个值最大 255 B。

### 4.2 遍历

```c
size_t off = 0;
uint8_t type, len;
const uint8_t *val;
while (wl_tlv_next(buf, buf_len, &off, &type, &val, &len) == 1) {
    /* 处理一个 TLV；未知类型直接跳过 */
}
```

- 返回 `1`：一个 TLV；`0`：正常结束；`-1`：长度越界。
- `wl_tlv_get` 返回第一个匹配项。

### 4.3 未知类型

- 读（`RADIO_GET` 的响应）：跳过未知类型。
- 写（`RADIO_SET`）：建议回 `WL_ERR_UNSUPPORTED`，避免“写了但没生效”不报错。

---

## 5. 配置口帧

### 5.1 布局

```text
偏移   长度   字段
0      2      AA 55
2      1      CMD
3      1      SEQ
4      2      LEN（大端）
6      LEN    DATA
6+LEN  2      CRC16（大端）
```

- CRC-16/CCITT-FALSE，覆盖 `AA` 到 DATA 末尾。
- `LEN ≤ 1024`。
- 半包缓存、粘包拆分；CRC 失败后向后找下一个 `AA 55`。

### 5.2 命令

| 命令 | 值 | 方向 |
|---|---|---|
| `GET_INFO` / `INFO_RSP` | `0x01` / `0x81` | 查询 / 应答 |
| `SCAN_START` | `0x02` | PC→设备 |
| `SCAN_RESULT` | `0x82` | 设备→PC |
| `BIND_CHANNEL` | `0x03` | PC→设备 |
| `UNBIND_CHANNEL` | `0x04` | PC→设备 |
| `GET_STATUS` | `0x05` | PC→设备 |
| `STATUS_RPT` | `0x85` | 设备→PC |
| `CFG_WRITE` | `0x06` | PC→设备 |
| `CFG_READ` / `CFG_READ_RSP` | `0x07` / `0x87` | 查询 / 应答 |
| `SERIAL_MCAST` | `0x08` | PC→设备 |
| `RADIO_GET` / `RADIO_RSP` | `0x09` / `0x89` | 查询 / 应答 |
| `RADIO_SET` | `0x0A` | PC→设备 |
| `FACTORY_RESET` | `0x0B` | PC→设备 |
| `REBOOT` | `0x0C` | PC→设备 |
| `DAP_SELECT` | `0x0D` | PC→设备 |
| `DAP_RELEASE` | `0x0E` | PC→设备 |
| `ACK` | `0x80` | 设备→PC |
| `DAP_STATUS_RPT` | `0x8D` | 设备→PC |
| `ERROR_RPT` | `0x8F` | 设备→PC |

### 5.3 参数 ID

`[4 位目标][12 位参数项]`：

| 目标 | 含义 |
|---|---|
| `0x0` | RP2040 自身 |
| `0x1` ~ `0x5` | 通道 1~5 的 node |
| `0xF` | 所有 node |

远端参数项：

| ID | 含义 | 长度 |
|---|---|---|
| `0x0005` | UART 波特率 | 4 B |
| `0x0006` | UART 帧格式 | 1 B |
| `0x00FF` | 提交保存 | 0 B |

### 5.4 示例

**GET_INFO（PC → 设备）**

```text
AA 55 01 00 00 00 29 EB
```

**ACK 成功（设备 → PC，应答 GET_INFO）**

```text
AA 55 80 00 00 02 00 01 1F FA
```

DATA = 状态 0 + 原命令 `0x01`。

**INFO_RSP（10 字节）**

```text
AA 55 81 00 00 0A | 01 00 01 00 05 00 00 05 00 00 | 8A 0B
```

DATA 解读：

| 偏移 | 值 | 含义 |
|---|---|---|
| 0~1 | `01 00` | 固件版本 1.0（大端） |
| 2 | `01` | 硬件版本 1 |
| 3 | `00` | 角色：主机 |
| 4 | `05` | 通道数 5 |
| 5 | `00` | 已绑定数 0 |
| 6 | `00` | 在线数 0 |
| 7 | `05` | 通道数（v2 追加） |
| 8 | `00` | DAP 状态：空闲 |
| 9 | `00` | DAP 当前通道：无 |

---

## 6. 解析器

### 6.1 算法

```text
while buffer has bytes:
    find A5 5A at offset i; drop bytes before i
    if fewer than 10 bytes: wait
    len = LE16(buf[8..9])
    if len > 1024: drop 1 byte; continue
    if fewer than 10+len+2 bytes: wait
    if crc16(buf[0 .. 10+len)) != LE16(buf[10+len .. 10+len+2)):
        drop 1 byte; continue
    output frame; consume 10+len+2 bytes
```

### 6.2 重同步

- CRC 失败或 LEN 越界时**只丢 1 字节**，保留后面的数据。
- 这样“坏帧 + 好帧”粘在一起时，好帧不会被一起丢掉。
- 解析器不会在已确认的帧内部找同步字。

### 6.3 缓冲区

| 结构 | 大小 | 说明 |
|---|---|---|
| `wl_parser_t` | 1036 B | 未完成帧的缓存 |
| `wl_frame_t` | 约 1036 B | 载荷被复制出来，解析下一帧不会破坏它 |

固件里应放静态区，或使用 ≥4 KB 栈的任务；不要放在默认主任务栈上叠加。

### 6.4 使用

```c
static wl_parser_t s_parser;
static wl_frame_t s_frame;

wl_parser_init(&s_parser);
/* 每次 UART DMA 块到达 */
wl_parser_feed(&s_parser, chunk, chunk_len);
while (wl_parser_next(&s_parser, &s_frame) == 1) {
    dispatch(&s_frame);
}
```

---

## 7. 典型时序

### 7.1 上电握手

```text
RP2040                      模块
   |---- HELLO ------------->|
   |<--- HELLO_ACK ----------|
   |<--- HEARTBEAT (1s) -----|
```

RP2040 每 500 ms 重发 HELLO 共 3 次，之后每秒重试一次；超过 1.5 s 收不到任何模块帧则重新握手。

### 7.2 发现与绑定

```text
PC        RP2040            模块                node
 | SCAN_START |                |                   |
 |----------->| DISCOVER_REQ   |                   |
 |            |--------------->|                   |
 |            | DISCOVER_RPT   |                   |
 |<-----------|----------------|                   |
 | BIND_CHANNEL                  |                   |
 |----------->| BIND_REQ       |                   |
 |            |--------------->| PAIR_ASSIGN       |
 |            |                |------------------>|
 |            |                |<--- PAIR_ACK -----|
 |            | BIND_RSP       |                   |
 |<-----------|----------------|                   |
```

### 7.3 串口数据

```text
PC 写 COM1
  → RP2040 CDC
  → SERIAL_DOWN（SRC=0x00, DST=0x11）
  → 模块
  → 空口
  → 节点 UART
```

上行反方向用 `SERIAL_UP`，模块按 SRC 找通道。

### 7.4 DAP 会话

```text
PC: DAP_SELECT(1)
  → RP2040: DAP_CTL(START,1)
  → 模块: 对所有节点 MODE_SET(1/PAUSE)，对节点 1 MODE_SET(2/DAP)
  → 全部 MODE_ACK
  → RP2040: ACK + DAP_STATUS_RPT(ACTIVE)
  → pyOCD ↔ RP2040: DAP_DATA ...
退出: DAP_RELEASE → MODE_SET(RESUME)
```

---

## 8. 测试向量

| 帧 | 十六进制 | 期望 |
|---|---|---|
| CRC 向量 | `"123456789"` | `0x29B1` |
| HELLO | `A5 5A 01 01 01 00 01 00 0E 00 01 01 05 06 00 04 DC 05 E8 03 27 00 00 00 6E 24` | TYPE=1、LEN=14、caps=0x27 |
| SERIAL_DOWN | `A5 5A 01 10 00 11 34 12 05 00 68 65 6C 6C 6F B0 AB` | SEQ=0x1234、载荷 "hello" |
| RADIO_CFG | `A5 5A 01 07 00 01 03 00 06 00 01 01 06 02 01 01 BA DF` | 两个 TLV |
| DAP_DATA | `A5 5A 01 20 00 11 02 00 05 00 01 00 00 02 00 89 E1` | 会话 1、DAP_Connect |
| GET_INFO | `AA 55 01 00 00 00 29 EB` | CMD=1、SEQ=0、LEN=0 |
| ACK | `AA 55 80 00 00 02 00 01 1F FA` | 成功 + 原命令 1 |
| INFO_RSP | `AA 55 81 00 00 0A 01 00 01 00 05 00 00 05 00 00 8A 0B` | 版本 1.0、5 通道、DAP 空闲 |

这些向量同时用于 `tests/protocol/test_wmp.c` 的回归；新增实现应能复现同样的字节。

---

## 9. 版本演进

| 变化 | 是否升 VER | 说明 |
|---|---|---|
| 新增 TYPE | 否 | 旧固件回 `WL_ERR_UNSUPPORTED` 或忽略 |
| 新增 TLV | 否 | 未知类型跳过 |
| HELLO 追加字段 | 否 | 解码接受 `LEN >= 14`，忽略尾部 |
| 帧头布局变化 | **是** | 例如增加字段、改字段顺序 |
| CRC 参数/覆盖变化 | **是** | 否则新旧无法互通 |
| 最大载荷变化 | 视情况 | 降低上限必须升版本；提高上限不强制 |

---

## 10. 常见问题

**Q：为什么 WMP 小端、配置口大端？**
配置口沿用 WirelessSerial，必须和现有上位机字节兼容；WMP 是新协议，统一小端，和 ARM 常见内存布局一致。

**Q：为什么用 CRC16 而不是 CRC32？**
帧最大 1 KB，CRC-16/CCITT 已能检出所有单/双比特错误、奇数位错误和 ≤16 bit 的突发错误，随机残余误码率约 1/65536。再加同步字和长度检查，足够；CRC32 会多 2 字节/帧。

**Q：载荷里出现 A5 5A 会误判吗？**
不会。解析器先定界（LEN），再校验 CRC，不会在已确认的帧内部找同步字。只有坏帧之后才逐字节重同步。

**Q：为什么串口数据不做重传？**
调试串口可接受丢包；重传会加重拥塞。需要可靠性的配置和 DAP 在 RP2040 做端到端确认。

**Q：SEQ 会回绕吗？**
会，2 字节回绕。串口数据不依赖它保证顺序；DAP 子序号是 1 字节回绕，靠窗口和 ACK 控制。

**Q：为什么 DAP 包不套 TLV？**
DAP 是 64 B 小包的热路径，固定头 + 不透明报文最省；TLV 只用在不追求性能的配置载荷。

**Q：32 位字段为什么不用结构体直接发送？**
避免编译器 padding 和不同架构的字节序差异。所有多字节字段都通过 `wl_put_*le` / `wl_get_*le` 显式序列化。

---

## 11. 空口帧（ESP-NOW profile）

bridge 与 node 之间的 ESP-NOW 载荷有两种，靠前两个字节区分：

| 载荷开头 | 类型 | 说明 |
|---|---|---|
| `A5 5A` | WMP 帧 | 数据面：`SERIAL_DOWN` / `SERIAL_UP` / `MODE_SET` 等原样承载 |
| `C3 3C` | 空口控制帧 | 发现、配对、心跳 |

### 11.1 控制帧布局

```text
偏移  长度  字段
0     2     SYNC = C3 3C
2     1     VER  = 0x01
3     1     TYPE
4     1     LEN  （载荷字节数，0..64）
5     LEN   PAYLOAD
5+LEN 2     CRC16（小端，CRC-16/CCITT-FALSE，覆盖 SYNC 到载荷末尾）
```

实现：`protocol/include/wl_air.h`、`protocol/src/wl_air.c`。

### 11.2 类型

| TYPE | 名称 | 方向 | 载荷 |
|---|---|---|---|
| `0x01` | `ANNOUNCE` | node → 广播 | 8 B：proto_ver、model、fw_ver(2, LE)、caps、保留(3) |
| `0x02` | `PAIR_ASSIGN` | bridge → node | 4 B：node_id、channel、保留(2) |
| `0x03` | `PAIR_ACK` | node → bridge | 2 B：node_id、status |
| `0x04` | `PAIR_CLEAR` | bridge → node | 无 |
| `0x05` | `HEARTBEAT` | node → bridge | 4 B：state、queue_pct、丢弃计数(2, **大端**) |

- `ANNOUNCE`、`PAIR_ASSIGN`、`PAIR_ACK` 不加密（双方尚无加密上下文）。
- `HEARTBEAT` 与数据帧使用派生 LMK 单播加密。
- ESP-NOW 的源 MAC 由 `esp_now_recv_info_t` 提供，不重复放进载荷。

### 11.3 密钥派生

```text
PMK = HMAC-SHA256(product_key, "WL-PMK")[0:16]
LMK = HMAC-SHA256(product_key, "WL-LMK" || node_mac)[0:16]
```

`product_key` 开发期使用 `protocol/include/wl_keys.h` 中的占位值，量产前必须替换；
bridge 与 node 必须使用同一份值，RP2040 不参与派生。

### 11.4 配对时序（加密切换）

```text
bridge                                  node
  | PAIR_ASSIGN (明文) ------------------>|
  |<---------------- PAIR_ACK (明文) -----|
  | 收到 ACK 后 mod_peer(encrypt)         | 等 esp_now_send 完成回调后 mod_peer(encrypt)
  |<---------------- HEARTBEAT (加密) ----|
  | BIND_RSP(ok, node_id) 给 RP2040       |
```

任何一方在对方准备好之前切换加密都会丢包，所以 node 必须先等 `PAIR_ACK` 的发送完成。
