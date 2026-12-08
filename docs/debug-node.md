# node 闭环调试手册

> 对象：`firmware/esp-now-2.4G/node`（ESP-NOW 节点 + 用户 UART + SWD 引擎）
> 关联：[plan-node.md](plan-node.md)、[bringup.md](bringup.md)、[issues.md](issues.md)
> 目的：一台设备、一份文档，按顺序确认 node 侧“配对—串口—SWD”全部正常，并记录踩过的坑。

---

## 1. 设备接口

| 接口 | 引脚/端口 | 说明 |
|---|---|---|
| 控制台 | UART0，115200，CH341 → `/dev/ttyUSBx` | ESP_LOG + SWD 控制台 |
| 用户 UART | TX=GPIO4，RX=GPIO5 | 透传到 `SERIAL_UP/DOWN` |
| 状态 LED | GPIO1，低电平点亮 | 未配对常亮、已连接熄灭、有数据翻转 |
| SWD | SWDIO=GPIO15，SWCLK=GPIO16，nRESET=GPIO9（可选） | P3.5 调试引擎 |
| ESP-NOW | 2.4 GHz | 与 bridge 通信 |

控制台和 bridge 一样是 UART0/115200；两块板都是 CH341，**编号可能互换**，用启动日志区分：

```
I (xxx) app: WirelessDAPLink node     ← node
I (xxx) app: WirelessDAPLink bridge   ← bridge
```

---

## 2. 构建与烧录（WSL）

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/node
idf.py -B /home/dai/build/wl_node build
idf.py -B /home/dai/build/wl_node -p /dev/ttyUSB0 flash
```

烧录端口按实际（bridge/node 可能互换）。烧录不会清 NVS，配对信息保留。

---

## 3. 启动检查

正常启动日志：

```
app: WirelessDAPLink node
radio: up: mac xx:xx:xx:xx:xx:xx ch 6
pair: restored: node 1, ch 6        ← 已配对
uart: UART1 921600 baud, TX 4 RX 5
led: LED on GPIO1
swd: pins: SWDIO 15, SWCLK 16, nRESET 9, clock 1000000 Hz (cpu 240000000 Hz, half 120 cycles, drive 0)
swdcmd: SWD console ready (swd idcode|read|write|reset|bench)
```

LED 对照：

| 状态 | LED |
|---|---|
| 未配对（广播中） | 常亮 |
| 已连接、无数据 | 熄灭 |
| 有数据 | 按数据事件翻转，300 ms 保持 |

---

## 4. 闭环 A：串口节点（P3）

### A1 配对

在 RP2040 配置口发起扫描/绑定（或 bridge 侧手工配对）。node 日志：

```
pair: unpaired, announcing on ch 6
pair: assigned node 1, ch 6 ...      ← 收到 PAIR_ASSIGN
```

RP2040 侧应看到 `ch1 bound to node 1`。

### A2 在线与透传

node 每 10 秒打印：

```
link: state paired, bridge online, drops 0, down 0, up 0, tx_fail 0
```

业务测试（node 用户 UART 的 TX/RX 短接）：

```powershell
python tests\usb\test_p3_single.py --channel 1
python tools\loopback.py --port COM51 --rate-kbps 8 --seconds 60
```

判定：字节一致；`drops` 不增长。

### A3 断链与恢复

1. 拔掉 bridge 电源：node 进入未在线但**不重新广播**，继续发心跳；
2. bridge 恢复：自动重新上线；
3. node 掉电重启：`pair: restored: node 1, ch 6`，不重新配对。

---

## 5. 闭环 B：SWD 引擎（P3.5）

### B1 硬件前提

| 项 | 要求 |
|---|---|
| 目标供电 | **目标独立供电**（USB 或自身电源），与 ESP32 共地 |
| 接线 | GPIO15→SWDIO、GPIO16→SWCLK、GND→GND；nRESET 可选接 GPIO9 |
| ST-Link | **必须全部拔掉**（USB 和排线），否则未上电的缓冲会钳住 SWD 线 |
| 线材 | 越短越好，10 cm 以内；SWCLK/SWDIO 尽量和 GND 绞在一起 |

### B2 控制台命令

| 命令 | 作用 |
|---|---|
| `swd diag` | 引脚、电平、驱动回读、方向切换耗时、实测时钟、最近一次 IDCODE |
| `swd clkcheck [n]` | 翻转 SWCLK 并回读引脚（不需要接线） |
| `swd loopback [n]` | 短接 GPIO15-GPIO16 后验证引脚通路 |
| `swd idcode [reset]` | 读 IDCODE；`reset` 表示复位期间连接 |
| `swd clock <hz>` | 设置 SWD 时钟（10 kHz ~ 10 MHz，实际上限约 3.9 MHz） |
| `swd turnaround <n>` | 调节请求与 ACK 之间的时钟数（1~8） |
| `swd sample [0\|1\|2]` | 读采样相位：0=低电平末尾（默认）、1=下降沿后、2=上升沿后 |
| `swd drive [-1\|0..3]` | 引脚驱动强度：0=5 mA（默认）、1=10 mA、2=20 mA、3=40 mA、-1=SDK 默认 |
| `swd idle [n]` | 每次传输后的空闲时钟（CMSIS-DAP idle cycles），默认 0 |
| `swd gap [us]` | AP 连续读字之间的间隔，默认 5 µs |
| `swd read <addr> [len]` | 通过 AP 读内存 |
| `swd write <addr> <val>` | 通过 AP 写内存 |
| `swd bench <addr> [kb] [iters]` | 批量读，统计吞吐与错误 |
| `swd wbench <addr> [kb]` | 批量写后读回校验，统计写/校验吞吐 |
| `swd dap <hex...>` | 把原始 CMSIS-DAP 请求交给 DAP 命令层执行（P5），打印响应 |
| `swd probe [req] [order]` | 原始请求抓 80 个时钟采样 |
| `swd perf [n]` | 计时 n 次 DP 读/写传输，测单次传输耗时 |
| `swd scan` | 扫描哪些请求字节能收到 ACK |
| `swd selftest` | DP 读写自检 |
| `swd dpw/apw/apr <addr> ...` | DP/AP 单寄存器读写 |
| `swd apseq` | 打印一步步的 AP 访问过程（排障用） |
| `swd clkout [hz] [sec]` | 持续输出 SWCLK，供万用表测量 |
| `swd ioout [hz] [sec]` | 持续输出 SWDIO，供万用表测量 |
| `swd txcheck [req]` | 逐位驱动请求并回读引脚，验证 SWDIO 输出路径 |
| `swd seq [0..3]` | 连接序列变体，默认 3（line reset 后不带低电平空闲时钟） |
| `swd faultphase [0\|1]` | FAULT 后是否补 33 个 dummy 时钟，默认 0（不补） |

### B3 分级验证

**S0 引脚与电平**

```
swd diag
```

预期：

```
SWDIO released: pull-up 1, pull-down 0
SWDIO driven: low reads 0, high reads 1 (expect 0/1)
SWDIO output enable after release: 0 (expect 0)
SWDIO output enable after io_output: 1 (expect 1)
SWDIO direction switch: ~130 ns per pair
SWDIO -1 mV with pull-down       (GPIO15/16 是 ADC2，读数为 -1；仅 ADC1 引脚有电压)
SWCLK -1 mV with pull-up
nRESET 3300 mV floating          (接 NRST 时约 3300)
knobs: sample 0, drive 0, idle 0, gap 5 us, nrst high (pad 1)
```

- 电压诊断只对 **ADC1** 引脚（GPIO1~10）有效；当前 SWD 在 GPIO15/16（ADC2），读数为 -1。
  判线时用 `swd ioout`/`swd clkout` + 万用表量目标引脚，正常约 1.6 V；
- 方向切换远大于 130 ns → `gpio_set_direction` 被用到，检查是否回到寄存器直写。

**S1 时钟输出**

```
swd clkcheck 100
```

预期 `0 bad of 200 samples`。不需要外部接线。

**S2 引脚通路**

拔掉目标线，用杜邦线短接 GPIO15 和 GPIO16：

```
swd loopback 100
```

预期 `0 bad of 200 samples`。失败说明节点侧引脚/固件问题，与目标无关。

**S3 低速握手**

```
swd clock 10000
swd idcode
```

预期读到合法 IDCODE：STM32F103C8T6（Cortex-M3 r2p0）为 `0x1BA01477`，
STM32F429（Cortex-M4）和较老的 F103（r1p0）为 `0x2BA01477`，M0 为 `0x0BB11477`。
`rc -2` 表示目标完全没有应答，先看 B5 的序列/FAULT 约束。

**S4 中速**

```
swd clock 100000
swd idcode        ×10
```

预期 10/10 正确。

**S5 目标频率（P3.5 验收档）**

```
swd clock 1000000
swd idcode        ×10
```

预期 10/10 正确（2026-12-08 实测 10/10；240 MHz CPU 下 SWCLK 实测 997 kHz，误差 0.3%）。
如果出现 `ack 7` 或错误 IDCODE，先确认驱动强度是默认的 5 mA（`swd diag` 看
`knobs: ... drive 0`），见 B5。

**S6 读 Flash 向量表**

```
swd read 0x08000000 16
```

预期首字是初始 SP（`0x2000xxxx`），次字是复位入口（`0x0800xxxx`）。

**S7 读 SRAM / 写回读**

```
swd read 0x20000000 8
swd write 0x20000000 0xA5A5A5A5
swd read 0x20000000 4
```

预期回读 `a5 a5 a5 a5`。

**S8 长读与吞吐（P3.5 验收）**

```
swd clock 1000000
swd bench 0x08000000 1024 1     # F429 2 MB Flash
swd clock 8000000
swd bench 0x08000000 1024 3     # 实际 7.49 MHz
```

2026-12-08 实测（F429，240 MHz CPU，默认 5 mA 驱动、seq 3、faultphase 0、
SWCLK/SWDIO 均为 dedicate GPIO 输出通道、块读 32 字/临界区）：

| 设置 | 实测时钟 | 内容 | 结果 |
|---|---|---|---|
| 1 MHz | 1.000 MHz | 1 MB × 1 | 通过，74.9 KB/s，waits 0 / faults 0 |
| 8 MHz | 7.49 MHz | 1 MB × 3 | 通过，323.2 KB/s，0 faults，校验和一致 |

- **读长度不要超过目标 Flash 容量**：超出会访问未映射地址，AP 返回 FAULT。
  F103C8T6 是 64 KB（160 MHz 固件下已验证 64 KB 读），F429 是 2 MB；
- 设置高于约 8 MHz 时实际时钟不再上升：实际天花板约 7.49 MHz（240 MHz CPU）；
- 时钟精度：10 k / 100 k / 500 k / 1 M / 2 M / 4 M / 8 M 设置下实测
  9996 / 99955 / 500000 / 1000000 / 1998001 / 3752345 / 7490636 Hz（≤0.1%，
  4 MHz 档受延迟环 4 周期整数粒度影响偏低约 6%）；
- 剩余固定开销主要是每比特一次 GPIO_IN 采样读的总线延迟；再往上需要 SPI 硬件时钟。

**写路径（`swd wbench`，F103C8T6，0x20000000 写 8 KB 后读回校验）**

| 设置 | 写吞吐 | 校验读吞吐 |
|---|---|---|
| 1 MHz | 77.6 KB/s | 73.9 KB/s |
| 4 MHz（实测 3.75 MHz） | 239.5 KB/s | 205.0 KB/s |
| 8 MHz（实测 7.49 MHz） | **386.2 KB/s** | 307.2 KB/s |

全部 0 errors、0 waits；写路径只发数据不采样，所以比读略快。

### B4 判读码

| 返回 | 含义 |
|---|---|
| `rc 0` | 成功 |
| `rc -1` | WAIT 重试用尽（AP 忙） |
| `rc -2` | 协议错误：ACK 非法或读数据校验错 |
| `rc -3` | 目标返回 FAULT |
| `rc -4` | 粘滞错误（CTRL/STAT 有 sticky 位） |
| `ack 1` | OK |
| `ack 2` | WAIT |
| `ack 4` | FAULT |
| `ack 6/7` | 采样非法 / 目标完全不驱动 |

### B5 已知的 AP 访问约束（重要）

1. **CSW 必须写 `0x00000052`**：`0x23000052` 带 MasterType/HNONSEC 位，这颗 DP 会拒绝并让 AP 进入 FAULT；
2. **AP 读是 posted 的**：`TAR` 写完后先做 DP 读 + AP 读排空，第一次 DRW 读返回 TAR 值，之后才是内存数据；
3. **AP 写之后要等**：写完 `DRW` 先打 8 个空闲时钟再读 `RDBUFF`，否则会失联；
4. **连接序列（2026-12-08，关键）**：line reset 之后**不能**再打低电平空闲时钟，
   要直接发 JTAG-to-SWD 切换序列（`swd seq 3`，现为默认）。旧序列
   （line reset → 4 个低电平时钟 → 切换）在 F103C8T6 上目标完全不回 ACK，
   抓 80 个时钟全是 1；`swd seq 0` 是旧序列，留作对照；
5. **FAULT 数据相位（2026-12-08，关键）**：目标返回 FAULT 后**不能**补 33 个
   dummy 时钟，否则 DP 进入协议错误态，下一条请求就是 `ack 7`。
   `swd faultphase 0` 现为默认；实测 FAULT 后紧接的 ABORT 写能正常 `ack 1`。
   这也是之前“复位后 AP 必挂”的根因（复位后第一次 AP 读会 FAULT）；
6. **驱动强度（2026-12-07）**：SDK 默认驱动强度（20 mA）在长杜邦线上振铃，高频下
   目标把请求位采错，DP 进入协议错误态。把 SWDIO/SWCLK 驱动强度降到 **5 mA**
   （`swd drive 0`，现为默认）；反过来设 `drive 3`（40 mA）会 100% 失败，
   `sample 1`（下降沿后立即采样）也会 100% 失败，可作为对照实验；
7. **GPIO 路径、时钟与块读写（2026-12-08）**：SWCLK/SWDIO 都路由到 dedicate GPIO
   输出通道（Xtensa `ee.wr_mask_gpio_out` 指令，无 APB 延迟）；读相位把 SWDIO
   切到开漏并用输出 1 释放总线，写相位切回推挽；`mem_read`/`mem_write` 都改为
   每 32 字一个块传输（临界区只进一次）；node CPU 240 MHz。时钟精度
   10 kHz~2 MHz ≤0.1%，实际上限约 7.49 MHz；1 MHz 读约 75 KB/s、7.5 MHz 读约
   323 KB/s、写约 386 KB/s；
8. **turnaround 固定 1**：改成 2 以上会直接失败（实测 ack 4/FAULT）；
9. **失败重连仍保留**：`swd_mem_read/write` 仍会在失败后重新 line reset 并重试
   最多 6 次，作为兜底；正常配置下不应触发；
10. **AP 必须先上电**：目标在 `CDBGPWRUPREQ` 未确认前接受 AP 写会回 ack 1，但下一条
   传输回 `ack 7` 并锁死。`DAP_Connect` 现在调用 `swd_ap_init()`（上电、选择 AP0、
   CSW=0x52），`swd read/write` 走 `select_ap0()` 本来就有这一步。

### B6 参考实现（备查）

- 参考项目已克隆在 `D:\Code\ESP32-Debugger`（未进本仓库）；
- 它是 CMSIS-DAP 官方代码 + ESP32-S3 适配，引脚已改为 6/7 并加了开机自检；
- 其 `PIN_SWDIO_OUT_DISABLE` 只是把线驱动为高、不释放总线，读 ACK 时会和目标抢线，
  实测 ACK 读成 `0x05`，**不要照抄它的 SWDIO 方向处理**；
- 它的 SPI 加速模式（40 MHz、SPI2 直写寄存器）可作为将来提速参考。

---

## 6. 参数与持久化

NVS 键：

| 键 | 内容 |
|---|---|
| `node_id` | 1~5 |
| `bridge_mac` | 绑定 bridge 地址 |
| `uart_baud` | 用户 UART 波特率（当前实测为 921600） |
| `uart_fmt` | 数据格式 |

注意：**NVS 里的波特率优先于 Kconfig**。如果改了 Kconfig 但现象不变，先确认 NVS 里的旧值。

---

## 7. 常见故障

| 现象 | 排查顺序 |
|---|---|
| 一直不配对 | bridge 不在信道 6；node 已有 node_id 但 MAC 不匹配；产品密钥不一致 |
| LED 常亮但 bridge 显示在线 | LED 极性配置 `WL_LED_ACTIVE_HIGH` 与实际电平不符 |
| 用户 UART 乱码 | NVS 里的 `uart_baud` 与目标不一致 |
| `swd idcode` 全频段 rc -2 | 先确认 `swd seq` 是 3（默认）；目标供电；线序；ST-Link 完全拔掉；GND 共地 |
| `swd diag` 电压显示 -1 | 正常：GPIO15/16 是 ADC2，电压诊断只支持 ADC1；用 `swd ioout`/`clkout` + 万用表量 |
| `swd read` 不久就失联 | 确认 `faultphase` 为 0（默认）、`drive` 为 0；读长度别超过目标 Flash |
| 复位后 AP 访问失败 | 确认 `faultphase 0`；这是 FAULT dummy 时钟导致的锁死 |
| 改了 Kconfig 不生效 | NVS 旧参数；或没有重新编译烧录 |

---

## 8. 已知限制

- 多节点公平调度未实现（ISSUE-001，bridge 侧）；
- 恢复出厂、参数“暂存→提交”、NVS 写失败上报未实现（P6）；
- SWD 引擎已在 F103C8T6（64 KB）和 F429（2 MB，1 MB × 3 通过）上验证；
  node 固定 240 MHz，SWCLK/SWDIO 走 dedicate GPIO，1 MHz 读约 75 KB/s、
  上限约 7.5 MHz（约 323 KB/s）；
- P5 的 DAP 层仍需把 `DAP_TransferConfigure` 的重试语义接上；
- 逻辑分析仪时序验证尚未做；
- connect-under-reset 需要 nRESET 接 GPIO9（当前目标未接），旧板上验证过 3/3。
