# bridge 闭环调试手册

> 对象：`firmware/esp-now-2.4G/bridge`（WMP 端点 + ESP-NOW + 配对/路由/存活）
> 关联：[plan-bridge.md](plan-bridge.md)、[bringup.md](bringup.md)、[issues.md](issues.md)
> 目的：一台设备、一份文档，按顺序确认 bridge 侧“供电—串口—ESP-NOW—配对—转发—恢复”全部正常。

---

## 1. 设备接口

| 接口 | 说明 |
|---|---|
| UART1 | 与 RP2040 相连的 WMP 承载，3 Mbit/s + 硬件流控 |
| ESP-NOW 2.4 GHz | 与 node 通信 |
| UART0 控制台 | 115200，经板载 CH341 枚举为 Windows/WSL 串口 |
| USB Serial/JTAG | 仅调试/烧录，不参与业务 |

UART1 引脚（[plan-bridge.md](plan-bridge.md) 默认）：

| 信号 | GPIO |
|---|---|
| TX | 17 |
| RX | 18 |
| RTS | 16 |
| CTS | 15 |

---

## 2. 构建与烧录（WSL）

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/bridge
idf.py -B /home/dai/build/wl_bridge build
idf.py -B /home/dai/build/wl_bridge -p /dev/ttyUSB0 flash
```

- 构建目录必须在 ext4（`/home/dai/build/...`），不要放 `/mnt/d`；
- 烧录端口按实际：WSL 下通常 `/dev/ttyUSB0` 为 bridge、`/dev/ttyUSB1` 为 node；
  两块板都是 CH341，**重新插拔后编号可能互换**，用启动日志确认：

```
I (xxx) app: WirelessDAPLink bridge   ← bridge
I (xxx) app: WirelessDAPLink node     ← node
```

- WSL 掉线时先在 Windows 侧重新 `usbipd attach --wsl --busid <id>`。

---

## 3. 读日志

控制台固定 UART0 115200。最省事的方式：

```bash
/home/dai/.espressif/tools/python/v5.5.4/venv/bin/python - <<'EOF'
import serial, time
s = serial.Serial("/dev/ttyUSB0", 115200, timeout=0.2)
time.sleep(6)
print(s.read(65536).decode("utf-8", "replace"))
s.close()
EOF
```

正常启动会看到：

```
radio: up: mac xx:xx:xx:xx:xx:xx ch 6
wmp: host HELLO received, capabilities negotiated
```

---

## 4. 闭环步骤

### 第 0 步：TTL 与 ESP-NOW 初始化

上电读日志，确认：

1. `radio: up: mac ... ch 6`；
2. 没有 `add peer ...` 失败；
3. 10 秒一次的统计行：
   `nodes: bound X, online Y, host_drop N, air_fail M`。

判定：`bound` 为 0 表示还没绑定；`host_drop`/`air_fail` 应为 0。

### 第 1 步：与 RP2040 握手

RP2040 上电后发 `HELLO`，bridge 回 `HELLO_ACK`。日志：

```
wmp: host HELLO received, capabilities negotiated
```

同时 RP2040 日志口出现 `module up: profile 1, nodes 5, ...`。

判定：两边日志都出现即可。若 RP2040 侧是 `module lost`，先查 UART 接线
（TX/RX 交叉、RTS/CTS 交叉、共地）和 `WL_WMP_USB_UART_ADAPTER` 是否一致。

### 第 2 步：发现与配对

在 PC 上通过 RP2040 配置口发起扫描/绑定（或用 `tools/fake_module.py` 的配置口工具）。
bridge 日志依次出现：

```
pair: PAIR_ASSIGN ch1 sent to xx:xx:xx:xx:xx:xx
pair: PAIR_ACK ch1, switched to encrypted
pair: ch1 bound, encrypted heartbeat received
route: node 1 online, rssi -45
```

判定：三步都出现，`node N online` 说明加密心跳通了。

### 第 3 步：业务通路

RP2040 侧执行：

```powershell
python tests\usb\test_p3_single.py --channel 1
python tools\loopback.py --port COM51 --rate-kbps 8 --seconds 60
```

判定：字节一致、丢弃计数不增长。bridge 侧只做转发，错误会体现在
`host_drop`、`air_fail` 和 `serial down to node %u dropped`。

### 第 4 步：离线与恢复

1. 断开 node 电源：1.5 s 内日志出现
   `live: node 1 offline (1500 ms)`，RP2040 收到 `NODE_EVENT(offline)`；
2. 恢复 node 电源：心跳恢复后 2 s 内 `route: node 1 online, rssi ...`；
3. 复位 bridge（按 RST 或重新上电）：
   RP2040 会重发 `BIND_REQ(restore=1)`，bridge 日志出现
   `pair: restore ch1 to xx:xx...`，随后 `encrypted heartbeat received`、`node 1 online`。
4. **不要擦除 node**：node 的 `node_id` 和 LMK 必须保留，否则需要重新配对。

### 第 5 步：解绑与替换

1. 通过配置口解绑：bridge 日志 `pair: unbind ch1`，随后向在线 node 发
   `PAIR_CLEAR`（`PAIR_CLEAR from node %u` 是 node 侧日志）；
2. 同一 MAC 绑第二个通道：应被拒绝，`MAC already bound to chN`；
3. 替换：先解绑旧 peer、等删除完成，再配对新地址；`esp_now_get_peer_num` 计数应正确。

---

## 5. 日志判读

| 日志 | 含义 |
|---|---|
| `radio: up: mac ... ch 6` | WiFi/ESP-NOW 初始化完成 |
| `ESP_NOW: Peer exists` | peer 重复添加，检查配对路径 |
| `wmp: host HELLO received` | 与 RP2040 握手成功 |
| `pair: PAIR_ASSIGN ...` | 已发配对指派 |
| `pair: PAIR_ACK chN, switched to encrypted` | 两阶段配对第二段完成 |
| `pair: chN bound, encrypted heartbeat received` | 绑定成功且加密通路通 |
| `pair: MAC already bound to chN` | 重复 MAC 被拒绝 |
| `pair: bind chN failed: ...` | 配对失败，原因在字符串里 |
| `route: node N online, rssi X` | 节点上线 |
| `live: node N offline` | 1.5 s 未收到该节点任何帧 |
| `host queue full, dropped` | RP2040 方向拥塞 |
| `serial down to node N dropped` | 无线发送失败被丢 |
| `nodes: bound X, online Y, host_drop N, air_fail M` | 10 秒周期统计 |

---

## 6. 常见故障

| 现象 | 排查顺序 |
|---|---|
| RP2040 一直 `module lost` | UART 交叉接错；流控线未接；波特率模式不一致 |
| `HELLO version` 不匹配 | 三端固件不同版本，统一重新编译 |
| 扫描为空 | node 未在信道 6 广播（已配对节点不再广播）；node 未上电 |
| 配对卡在 `PAIR_ASSIGN` | node 侧 MAC/信道写错；node 固件版本不一致 |
| 配对后节点不上线 | LMK 派生不一致（检查产品密钥是否一致）；加密 peer 添加失败 |
| 节点频繁 offline | 供电不稳、距离远、信道干扰；看 `rssi` 与 `air_fail` |
| 复位后不恢复 | RP2040 绑定表为空或坏槽；`restore chN timeout` 表示重试 3 次失败 |
| 吞吐下降 | 见 ISSUE-001，多节点调度未实现，先按单节点验收 |

---

## 7. 已知限制

- 多节点公平调度未实现（直发 + 互斥），见 [issues.md](issues.md) ISSUE-001；
- 恢复重试 1.2 s × 3 次，若 node 上电更慢会跳过该通道；
- 信道不是 6 时，新 node 无法被发现；
- 加密 peer 上限 6/7，5 节点方案内够用；
- DAP 仲裁没有独立的主机注入入口，端到端验收依赖 RP2040 的 DAP 会话（P5 第 4 步）。

---

## 8. DAP 转发与模式仲裁（P5）

bridge 不解析 CMSIS-DAP，只做转发与模式仲裁：

| 帧 | 行为 |
|---|---|
| `DAP_CTL(START,k)`（dst = 节点） | 向所有在线节点单播 `MODE_SET(PAUSE)`，收齐 `MODE_ACK` 后给 k 发 `MODE_SET(DAP)`，k 确认后回 `START_ACK` |
| `DAP_CTL(STOP)` | 向所有在线节点发 `MODE_SET(NORMAL)`，回 `STOP_ACK`；k 已失联也照发其余节点 |
| `DAP_DATA` / `DAP_ACK` | 仅会话 ACTIVE 且 dst = k 时原样转发，其余丢弃 |
| `SERIAL_DOWN` | 会话启动/活动期间丢弃（所有节点都不得收到串口数据） |

- 启动阶段总超时 2 s；超时回 `START_FAIL(WL_ERR_TIMEOUT)` 并恢复所有节点；
- 节点离线：启动阶段回 `START_FAIL(WL_ERR_NOT_FOUND)`，会话中回 `STOP(WL_ERR_NOT_FOUND)`；
- `MODE_ACK` 由 bridge 消费，不转发给 RP2040；
- 状态机在 `wmp` 任务里每 20 ms 推进一次，WiFi 回调只改标志。

日志：

```
I (xxx) dap: start ch1, pausing 1 node(s)
I (xxx) dap: active ch1, serial paused
I (xxx) dap: stop, serial resumed
W (xxx) dap: ch1 offline, session stopped
```

已回归：烧录 bridge 后 RP2040 绑定自动恢复、节点在线；经通道 1 发送 61 B，
节点 `down` 计数正好 +61，链路无新增 `tx_fail`。RP2040 会话接入后
`DAP_SELECT` → START/ACTIVE、`DAP_RELEASE` → IDLE 全链路通过（见 bringup 3.8）。

> 停等重传超时按实测空口往返从 10 ms 调到 **50 ms**；启动仲裁超时仍是 2 s。
