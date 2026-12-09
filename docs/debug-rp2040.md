# RP2040 闭环调试手册

> 对象：`firmware/rp2040`（USB 复合设备 + WMP 主机 + 绑定表）
> 关联：[plan-rp2040.md](plan-rp2040.md)、[bringup.md](bringup.md)、[issues.md](issues.md)
> 目的：一台设备、一份文档，按顺序做完即可确认 RP2040 侧“接线—固件—协议—数据通路”全部正常。

---

## 1. 设备接口

| 接口 | 说明 |
|---|---|
| `WL Config` | 配置口，扫描/绑定/解绑/参数读写 |
| `WL Channel1..5` | 5 路业务串口，对应 5 个 node |
| `WL Log` | 日志口，HELLO、绑定、模块丢失等都在这里 |
| `WL CMSIS-DAP` | P5 才启用，当前固件无 DAP 功能 |
| `WL Reset` | 预留 |

UART1 与 bridge 的连接（以 [config.h](../firmware/rp2040/src/config.h) 为准）：

| 信号 | GPIO |
|---|---|
| TX | 4 |
| RX | 5 |
| RTS | 6 |
| CTS | 7 |

两种对端模式（`config.h` 的 `WL_WMP_USB_UART_ADAPTER`）：

| 值 | 用途 | 参数 |
|---|---|---|
| `0` | 真实 bridge | 5 Mbit/s + 硬件流控 |
| `1` | USB-UART 适配器 / 假模块 | 921600，无流控 |

---

## 2. 构建

前提：Pico SDK 2.3.1、系统 CMake、预编译 picotool 2.3.1 已配好（见 `firmware/rp2040/.vscode/settings.json`）。

```powershell
powershell -ExecutionPolicy Bypass -File tools\build_rp2040.ps1 `
    -Source firmware\rp2040 -Build firmware\rp2040\build
```

- VS Code 的 **Compile** 按钮走同一个脚本（`tasks.json`）；
- 脚本只在 `build/CMakeCache.txt` 不存在时重新 configure，适合编译按钮复用；
- 产物：`firmware/rp2040/build/wireless_daplink_rp2040.uf2`。

---

## 3. 烧录

### 3.1 免按键（推荐）

```powershell
powershell -ExecutionPolicy Bypass -File tools\flash_rp2040.ps1 `
    -File firmware\rp2040\build\wireless_daplink_rp2040.uf2 -Port COM48
```

原理：对 `WL Log` 口做 1200 baud 打开/关闭，设备复位进 BOOTSEL，脚本等待
`RPI-RP2` 盘出现后复制 UF2，再等待重新枚举。

### 3.2 手动 BOOTSEL

按住 BOOTSEL 上电，把 UF2 复制到 `RPI-RP2` 盘，设备自动重启。

### 3.3 烧录后必做

端口会重新枚举，**重新运行一次改名脚本**：

```powershell
powershell -ExecutionPolicy Bypass -File tools\rename_rp2040_ports.ps1
```

确认设备管理器里出现 `WL Config`、`WL Channel1..5`、`WL Log` 等 7 个接口。

---

## 4. 闭环步骤（由浅入深，每步都有判定标准）

### 第 0 步：纯主机自检（不需要硬件）

```powershell
python tools\wmp_selftest.py
ctest --test-dir tests\build --output-on-failure
```

判定：两条命令退出码均为 0。

### 第 1 步：UART1 物理回环

1. 断开 bridge，把 RP2040 的 GPIO4（TX）与 GPIO5（RX）短接；
2. 用 USB-UART 适配器接 PC 不参与此步（仅用于对照时接上）；
3. 通过配置口或日志口观察：绑定后发送的业务数据应原样返回。

判定：`loopback.py` 逐字节一致（见第 4 步命令，通道用假模块）。

### 第 2 步：假模块联调（P2 验收）

前提：`WL_WMP_USB_UART_ADAPTER=1`，USB-UART 适配器接 GPIO4/5（TX/RX 交叉）、
GND 共地、适配器端口未被占用。

```powershell
python tests\usb\test_p2_link.py --adapter COM8 --baud 921600
```

判定：脚本输出 9 项全部通过（握手 ×2、扫描 5 条、绑定、通道回显、模块断开/恢复）。
日志口应看到：

```
link module up: profile 1, nodes 5, addr_len 6, payload 1024, ...
link ch1 bound to node 1
link module lost: no frame for 1500 ms
link module up: ...
```

### 第 3 步：真实 bridge 联调

前提：`WL_WMP_USB_UART_ADAPTER=0`（5 Mbit + 流控），CTS/RTS 交叉接好。

```powershell
python tests\usb\test_p2_link.py --no-fake
```

判定：扫描/绑定/回显通过。断线项由脚本跳过（bridge 一直供电），需要手动做第 5 步。

### 第 4 步：单节点业务通路（P3 验收）

前提：bridge 与 node 已完成配对，node 用户 UART 的 TX/RX 短接。

```powershell
python tests\usb\test_p3_single.py --channel 1
python tools\loopback.py --port COM51 --rate-kbps 8 --seconds 60
```

判定：字节完全一致；`CH_STATUS_RPT` 的丢弃计数不增长。

### 第 5 步：断链与恢复

1. 拔掉 node 电源：日志口 1.5 s 内出现 `node 1 offline`，bridge 侧发 `NODE_EVENT(offline)`；
2. 恢复 node 电源：2 s 内重新上线；
3. 复位 RP2040（RUN 脚接地或重新插拔）：日志出现 `restore chN (node N)` 与
   `restore finished`，通道自动恢复，不需要重新配对。

### 第 6 步：多通道

```powershell
python tests\usb\test_5ch.py
python tests\usb\test_wmp_throughput.py --rate-kbps 20
```

判定：5 路并发字节一致；吞吐脚本每路 20 KB/s 运行 10 秒无错误。

---

## 5. 日志判读（WL Log）

| 日志 | 含义 |
|---|---|
| `module up: profile %u, nodes %u, ...` | bridge HELLO 成功，能力协商完成 |
| `short HELLO: len %u` | 帧长不对，检查对端固件版本 |
| `HELLO version %u, expected %u` | 协议版本不匹配，三端要同版本 |
| `module lost: no frame for %u ms` | 1.5 s 没有收到任何帧，UART 或对端挂了 |
| `ch%u bound to node %u` | 绑定成功 |
| `bind ch%u failed: status %u` | bridge 侧拒绝（重复 MAC、配对失败等） |
| `restore ch%u (node %u)` / `restore finished` | 上电自动恢复 |
| `restore ch%u timeout, skipped` | 恢复重试 3 次仍失败，跳过该通道 |

---

## 6. 常见故障

| 现象 | 排查顺序 |
|---|---|
| 没有 7 个 COM 口 | USB 线只供电不传数据；先跑 rename 脚本；检查 `WL_USB_VID/PID` |
| 日志口无输出 | 烧录未成功（UF2 未复制完整）；日志口选错 |
| `module lost` 反复出现 | UART 交叉接错、波特率/流控不匹配（模式 0/1 选错） |
| 扫描无结果 | bridge 不在线（没有 HELLO）；假模块未启动 |
| 绑定失败 | 该 MAC 已绑定到其它通道；bridge 侧配对失败 |
| 复位后通道不恢复 | 绑定表未落盘（看 `BIND ch%u, up=%d, pend=%u` 的 `pend`）；flash 扇区被擦 |
| 吞吐低/丢帧 | 见 ISSUE-001：多节点调度未实现，1~2 节点直发模型够用 |

---

## 7. 已知限制

- CMSIS-DAP 接口未实现（P5 范围）；
- 多节点公平调度未实现，见 [issues.md](issues.md) ISSUE-001；
- picotool 必须用预编译 2.3.1，自己源码编译的版本会报 Access violation；
- 改名脚本在换 PID、重装驱动、重新插拔后需要重跑。
