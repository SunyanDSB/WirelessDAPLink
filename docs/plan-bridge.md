# bridge 固件执行计划

> 关联：[总体计划](plan.md)、[架构](architecture.md)、[协议](protocol.md)
> 兄弟计划：[RP2040](plan-rp2040.md)、[node](plan-node.md)

---

## 0. 职责与接口

| 对外接口 | 对端 | 协议 |
|---|---|---|
| UART1 + RTS/CTS | RP2040 | WMP 帧 |
| ESP-NOW 2.4 GHz | node | 自定义空口帧 |
| USB Serial/JTAG | PC（仅调试/烧录） | 不参与业务流程 |

**持有**：peer 表、发现缓存、配对与密钥、节点存活判定、每节点队列、发送调度。
**不持有**：绑定表、通道号、DAP 窗口、SWD。

---

## 1. 构建环境

| 项 | 值 |
|---|---|
| 框架 | ESP-IDF v5.5.4（EIM，WSL） |
| 目标 | esp32s3 |
| 语言 | C11（不使用 C++） |
| 构建目录 | `/home/dai/build/wl_bridge`（ext4，勿放 `/mnt/d`） |
| 产物 | `wl_bridge.bin` |

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/bridge
idf.py -B /home/dai/build/wl_bridge build
```

`sdkconfig.defaults` 必须包含：

```
CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM=6
CONFIG_ESP_WIFI_TASK_PINNED_TO_CORE_0=y
CONFIG_FREERTOS_UNICORE=n
CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
```

### 1.1 语言约束

- 全部 **C11**，不使用 C++。
- 代码主体是 ESP-IDF 回调、FreeRTOS 队列和 ESP-NOW 收发；引入 C++ 只会增加
  `extern "C"` 边界与 libstdc++ 负担，没有对应收益。
- 每个模块一对 `xxx.h` / `xxx.c`，提供 `init` / `poll` / `handle` 入口；
  模块状态放 `.c` 内的 `static` 结构，不跨文件暴露。
- `protocol/include` 按 C 头文件使用，不修改定义。

---

## 2. 目录与模块

| 路径 | 内容 | 阶段 |
|---|---|---|
| `main/app_main.c` | 初始化、任务创建 | P2 |
| `main/link/uart_port.c` | UART1 驱动、WMP 帧收发 | P2 |
| `main/link/wmp.c` | 帧分发、`HELLO`、能力 | P2 |
| `main/net/discover.c` | `ANNOUNCE` 监听与缓存 | P3 |
| `main/net/pair.c` | peer 增删、LMK 派生、配对握手 | P3 |
| `main/net/route.c` | 每节点队列、串口/DAP 路由 | P3 |
| `main/net/liveness.c` | 心跳与离线判定 | P3 |
| `main/radio/radio.c` | WiFi/ESP-NOW 初始化、信道、PMK | P3 |
| `main/radio/crypto.c` | PMK / LMK 派生（mbedtls HMAC-SHA256） | P3 |
| `main/cfg_forward.c` | 远端参数转发 | P6 |
| `main/ota_server.c` | 节点 OTA 转发 | P6 |

`main/` 下按职责分目录：`link/`（与 RP2040 的 UART 承载）、`net/`（发现、配对、路由、存活）、
`radio/`（ESP-NOW 与密钥）、`app_main.c` 只做装配。跨目录引用带前缀，例如
`#include "net/pair.h"`。

组件依赖：`wl_wmp`（protocol/include）、`wl_config`（NVS）、`wl_ota`。

---

## 3. 阶段任务

### P2 WMP 承载层

**入口**：P0 头文件可用。

**实现要点**

1. UART1 引脚（以硬件引脚表为准，默认）：

   | 功能 | GPIO |
   |---|---|
   | TX | 17 |
   | RX | 18 |
   | RTS | 16 |
   | CTS | 15 |

   约束：避开 19/20（USB）、26~32（Flash/PSRAM）、0/3/45/46（strapping）。
2. 初始化顺序：`uart_param_config` → `uart_set_pin` →
   `uart_set_hw_flow_ctrl(UART_NUM_1, UART_HW_FLOWCTRL_CTS_RTS, 0)` →
   `uart_driver_install(UART_NUM_1, 4096, 0, 0, NULL, 0)`（不启用 UART 事件队列，
   由 RX 任务读驱动环形缓冲）。
   Kconfig `CONFIG_WL_UART_FLOW`（默认 y）：联调未接 CTS 时关闭，避免发送被阻塞。
3. 接收任务 `uart_rx_task`：读 512 B 块，喂 WMP 解析器；解析器需缓存完整一帧
   （最大 1036 B）；解析结果投递给 `wmp` 分发。
   发送任务 `uart_tx_task`：从 4 KB 流缓冲取出并写 UART；`wmp_send` 只入缓冲，超时 10 ms 返回失败。
4. `HELLO_ACK` 字段：

   | 字段 | 值 |
   |---|---|
   | `proto_ver` | 1 |
   | `profile_id` | `0x01`（ESP-NOW 2.4G） |
   | `max_payload` | 1024（UART 承载上限；串口帧策略上 ≤512） |
   | `max_nodes` | 5 |
   | `addr_len` | 6 |
   | `link_timeout_ms` | 1500 |
   | `status_period_ms` | 1000 |
   | `caps` | `BROADCAST + ENCRYPT + RSSI + LINK_EVENT` |

   **v1 不置位 `TX_RESULT` 和 `NODE_OTA`**：`esp_now_send` 的发送回调只带对端地址与状态，
   没有应用层序号，无法可靠地把结果对应到具体帧；DAP 重传由 RP2040 超时兜底。
   P6 实现 OTA 后再置位 `NODE_OTA`。
5. 模块状态 `HEARTBEAT`：每 `status_period_ms` 发一次，带队列水位与 WiFi 状态。
6. 回环模式：Kconfig `CONFIG_WL_BRIDGE_LOOPBACK`（P2 默认 y）。除把收到的帧原样回发外，
   还回假节点结果（`DISCOVER_RPT` × 5、`BIND_RSP`、`UNBIND_RSP`、`NODE_EVENT`）并把
   `SERIAL_DOWN` 回显为 `SERIAL_UP`，用于没有 ESP-NOW 时与 RP2040 联调；P3 起默认关闭。

**验收**

- RP2040 在 1 s 内完成 `HELLO`，能力打印与上表一致。
- 断开 UART 2 s 内 RP2040 重新握手；恢复后自动重连。
- 回环模式下配置口「扫描/绑定」可走通（假结果）。

---

### P3 ESP-NOW profile + 单节点

**入口**：P2 通过；node 侧同步开发。

#### 3.1 无线初始化（固定顺序）

```c
nvs_flash_init();
esp_netif_init();
esp_event_loop_create_default();
esp_wifi_init(&cfg);                 // WIFI_INIT_CONFIG_DEFAULT()
esp_wifi_set_storage(WIFI_STORAGE_RAM);
esp_wifi_set_mode(WIFI_MODE_STA);
esp_wifi_start();
esp_wifi_set_ps(WIFI_PS_NONE);
esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE);
esp_now_init();
esp_now_set_pmk(pmk16);              // 与 node 相同
esp_now_register_recv_cb(on_recv);
esp_now_register_send_cb(on_send);
add_peer(broadcast_mac, encrypt=false);
```

- `esp_now_peer_info_t.channel = 0`（跟随当前信道），`ifidx = WIFI_IF_STA`。
- 信道切换必须同时更新 WiFi 信道与所有 peer 的 `channel`（用 0 可避免重设）。
- 加密 peer 上限：头文件 `ESP_NOW_MAX_ENCRYPT_PEER_NUM = 6`，
  Kconfig 默认 7，可调到 17；5 个节点在两种口径下都够用。

#### 3.2 发现

- 监听广播 `ANNOUNCE`（8 B：版本、MAC、型号、固件版本），不加密。
- **配对发现固定在信道 6**：未配对 node 只在 6 上广播；网络信道不是 6 时，
  `DISCOVER_REQ` 直接回「不支持」，避免打断已建立的链路。
- 缓存 16 条，TTL 3 s；同 MAC 更新 RSSI 与时间戳。
- `DISCOVER_REQ` → 遍历缓存发 `DISCOVER_RPT`（地址、RSSI、名称、已绑定标志、最后一条）。

#### 3.3 配对（两阶段，切换加密）

1. `BIND_REQ(channel, addr)`：
   - 派生 `LMK = HMAC-SHA256(product_key, "WL-LMK" || addr)[0:16]`
   - `esp_now_add_peer(addr, encrypt=false)`
   - 单播 `PAIR_ASSIGN(node_id = channel, channel = 6)`（**不加密**）
2. node 收到后：保存 node_id、bridge MAC；以 `encrypt=false` 添加 bridge peer；回 `PAIR_ACK`（不加密）。
3. bridge 收到 `PAIR_ACK`：`esp_now_mod_peer(addr, encrypt=true, lmk)`；
   node 在发出 `PAIR_ACK` 后**立即**切换为加密（见 node 计划）。
4. 双方以加密 `HEARTBEAT` 确认链路：任一侧 2 s 内未收到加密帧 → 配对失败并回滚；
   收到 → bridge 回 `BIND_RSP(ok, node_id)`。

> 配对帧不加密是刻意的：双方在交换 peer 信息之前都还没有对方的加密上下文。
> 风险与缓解见第 5 节。

#### 3.4 数据面

- `SERIAL_DOWN` → 查 node 队列 → `esp_now_send(addr, frame, len)`。
  发送采用**停等**：每帧等 `esp_now_send` 的完成回调再发下一帧；返回 `ESP_ERR_ESPNOW_NO_MEM`
  时每 2 ms 重试，最多 50 ms。队列满会沿 UART 流控对 RP2040 形成背压，而不是丢帧。
  ESP-NOW v2 的硬上限是 1470 B；本项目 WMP 载荷上限 1024 B，串口帧按 ≤512 B 生成，
  DAP 帧最大 515 B（512 包 + 3 B 头），因此**无需分片**。
- 空口收到的 `SERIAL_UP` → 校验帧头后按 `SRC` 投递到 UART 发送队列。
- 每节点下行/上行队列各 4 KB；上行满丢弃并计数，下行满则阻塞 `route` 任务。
- 调度：轮转，每节点每轮最多 8 帧，DAP 队列优先。
- **RSSI**：`esp_now_recv_info_t.rx_ctrl->rssi` 在回调内复制，随 `NODE_EVENT` 上报。

#### 3.5 存活

- node 每 500 ms 发加密 `HEARTBEAT`；bridge 更新 `last_seen`。
- `esp_timer` 每 200 ms 扫描：`now - last_seen > 1500 ms` → 标记离线，发 `NODE_EVENT(offline)`。
- 节点恢复后收到心跳 → 标记在线，发 `NODE_EVENT(online)`。
- 重试退避：节点离线后不主动发包；等待其心跳。

**验收**

- 一台 node 上线，COM1 双向 8 KB/s 回环 10 分钟无断链。
- 断开 node 电源：1.5 s 内 `NODE_EVENT(offline)`；恢复后 2 s 内上线。
- `DISCOVER_RPT` 的 RSSI 与实测信号强弱一致（±5 dBm）。
- 加密验证：把 node 的 LMK 改错，数据不再通过，pair 失败。

---

### P4 多节点与绑定维护

**入口**：P3 单节点通过。

**实现要点**

1. peer 表：5 个节点 + 1 个广播，共 6，低于总数上限 20、加密上限 6/7。
2. 恢复：RP2040 启动后对每项发 `BIND_REQ(restore=1)`：
   - 若 peer 已存在 → `esp_now_mod_peer` 更新 LMK；
   - 若不存在 → 直接以 `encrypt=true` 添加 peer，并发加密 `HEARTBEAT`。
   - **不重发 `PAIR_ASSIGN`**：node 恢复出厂后会丢失 node_id，需要用户重新绑定。
3. 同一物理地址不允许绑两个通道：查表拒绝。
4. 解绑：`UNBIND_REQ` → 删除 peer → 若 node 在线，发 `PAIR_CLEAR`（加密）→ 回 `UNBIND_RSP`。
5. 替换：先解绑并等待旧 peer 删除，再绑定新地址。
6. 多节点发送：所有 ESP-NOW 发送由互斥量串行（串口帧、心跳共用），
   顺序由 RP2040 对 5 路通道的轮询决定；每节点独立的队列/限速尚未实现，留待多节点实测后补（见 [issues.md](issues.md) ISSUE-001）。
7. 节点表重建期间（`HELLO` 后 2 s）暂停数据面，避免向未就绪 peer 发帧。

**验收**（个人项目口径，按手头节点数裁量）

- 可用节点同时在线，10 分钟无断链；单路 ≥ 6 KB/s。
- 只灌一路时，其余通道心跳保持 500 ms 左右。
- 重启 bridge 后无需重新配对：RP2040 发 `restore=1`，bridge 以加密 peer + 心跳恢复，节点自动上线。
- 解绑/替换后 `esp_now_get_peer_num` 计数正确。

---

### P5 DAP 转发与模式切换

**入口**：P3.5 SWD 已通过；RP2040 侧 DAP 会话可用。

**实现要点**

1. `DAP_DATA` / `DAP_ACK` 原样转发，不解析 CMSIS-DAP 内容。
2. DAP 使用独立高优先级队列；暂停期间串口队列不发送。
3. `DAP_CTL(START,k)`：
   - 向 5 个节点广播 `MODE_SET(PAUSE)`（逐个单播，收 `MODE_ACK`）
   - 向节点 k 发 `MODE_SET(DAP)`
   - 全部确认或 2 s 超时后回 `START_ACK` / `START_FAIL`
4. 退出：`DAP_CTL(STOP)` → 向所有节点发 `MODE_SET(RESUME)`；即使 k 失联也要发。
5. 节点离线时主动上报 `DAP_CTL(STOP, reason=offline)`。

**验收**

- pyOCD 经 bridge 识别探针、读 IDCODE、烧录 256 KB。
- 进入 DAP 后，5 个节点均不再收到 `SERIAL_DOWN`。
- 退出后串口 1 s 内恢复。
- 断开选中节点：RP2040 收到停止事件，其余节点恢复。

---

### P6 配置转发与 OTA

**入口**：P5 通过。

**实现要点**

1. `CFG_REQ` / `CFG_RSP` 按 `DST` 转发，不解析参数。
2. `OTA_BEGIN`：记录 size/crc，向 node 转发；`OTA_DATA` 每片 512 B，停等确认，3 次重试；
   `OTA_END` 后等待 node 校验结果。
3. 自身升级：首版通过本板 USB Serial/JTAG（`idf.py flash`）；
   **不实现**经 RP2040 的串口下载，避免在 P6 引入新的 bootloader 协议。
4. `RADIO_CFG_REQ/RSP`：读写信道、发射速率。
   写信道时：向所有在线节点发新信道 → 收齐所有节点的 `RADIO_CFG_RSP` → bridge 自己切换
   `esp_wifi_set_channel` 并更新 peer；2 s 内未收齐则回滚。
   **网络信道 ≠ 6 时无法发现新节点**，新增节点需先把网络切回 6 或重新配对。

**验收**

- 远端参数经 bridge 读写成功，超时回 `ACK(3)`。
- 1 MB 节点固件 OTA 完成，版本号变化，重启后 node_id 保留。
- OTA 过程中断电，重启仍运行旧固件（回滚）。
- 信道从 6 切到 11，5 个节点全部恢复在线。

---

## 4. 任务模型与内存

| 任务 | 核心 | 优先级 | 职责 |
|---|---|---|---|
| WiFi / ESP-NOW | core0 | SDK 默认 | 射频；回调只入队 |
| `uart_rx_task` | core1 | 10 | 读 UART、拆 WMP |
| `route_task` | core1 | 9 | 查表、入队、发送调度 |
| `liveness_timer` | core0 | — | 200 ms 扫描离线 |
| `uart_tx_task` | core1 | 8 | 发送 WMP 帧 |

- **回调禁止阻塞**：`esp_now_recv_cb` 内只复制地址/RSSI/长度并投队列。
- 队列：每节点下行 4 KB、上行 4 KB；UART 发送环 4 KB。
- 不允许在回调里调用 `esp_now_send`；统一由 `route_task` 发送。
- 看门狗：`route_task` 每轮喂狗；任何等待 ≤ 100 ms。

---

## 5. 风险

| 风险 | 影响 | 处置 |
|---|---|---|
| ESP-NOW 回调阻塞 | 丢包、看门狗 | 回调只入队；发送全部在任务里 |
| 加密 peer 上限 | 第 6 个节点无法加密 | 本方案 5 个；超限时调 Kconfig 或改不加密（不推荐） |
| 配对帧不加密被伪造 | 未授权节点被绑定 | 绑定由用户主动触发；node 记住首个 bridge MAC；后续可升级为带 nonce 的配对 |
| 未关省电导致 RTT 抖动 | DAP 时延大 | `WIFI_PS_NONE`，固定信道 |
| 5 路并发时某路饿死 | 串口卡顿 | 轮转 + 每轮上限 |
| 信道切换时 peer 失效 | 全部离线 | 先通知、再统一切换；peer `channel=0` |
| 自身升级引入新协议 | 进度风险 | 首版只用 USB；UART 下载留到后续 |

---

## 6. 阶段门禁

- P2 出口：握手 + 假模块流程 + 断线重连全部通过。
- P3 出口：单节点 8 KB/s 10 分钟；加密与离线判定验证通过。
- P4 出口：5 节点并发与复位恢复通过。
- P5 出口：pyOCD 烧录成功；模式切换无残留。
- P6 出口：配置与 OTA 全流程通过。
