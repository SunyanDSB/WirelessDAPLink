# USB 测试

这些脚本只用于验证 USB 侧行为，不参与固件业务逻辑。

| 脚本 | 用途 |
|---|---|
| `test_5ch.py` | 5 路通道同时收发回环，校验字节一致性与吞吐 |
| `test_p2_link.py` | P2 WMP 链路验收：握手、扫描、绑定、通道回显、断线重连 |
| `test_wmp_throughput.py` | 5 路 WMP 吞吐：按目标速率灌数据并逐字节校验 |
| `test_p3_single.py` | P3 单节点验收：等通道上线、回环校验、丢弃计数不增长 |
| `test_p5_dap_node.py` | P5 node DAP 命令层：经串口注入 CMSIS-DAP 请求，校验 Info/Transfer/TransferBlock |
| `test_p5_dap_e2e.py` | P5 端到端：配置口 DAP_SELECT/RELEASE、模式仲裁、串口暂停、WinUSB 数据面（`--no-usb` 可跳过） |
| `dap_host_crash.py` | 异常退出恢复：发一条 DAP 请求不读响应就退出，验证下一个主机不再读到残留响应 |
| `winusb_dap.py` | Windows 下直接走 WinUSB 打开 CMSIS-DAP 接口的辅助模块（不依赖 pyusb） |

## test_p3_single.py

前提：通道已在空口完成配对；节点用户 UART 的 TX/RX 短接。脚本不做配对，
只验证在线状态、透传和计数。

```powershell
python tests/usb/test_p3_single.py --channel 1
python tests/usb/test_p3_single.py --channel 1 --rate-kbps 8 --seconds 600
```

第二条对应 P3 验收（8 KB/s 持续 10 分钟），结束后检查 `CH_STATUS_RPT` 的丢弃计数没有增加。

## test_wmp_throughput.py

前提：P2 固件处于 bridge 模式，bridge 运行回环固件。脚本会自动绑定 5 个通道。

```powershell
python tests/usb/test_wmp_throughput.py                          # 5 x 20 KB/s
python tests/usb/test_wmp_throughput.py --rate-kbps 24           # 5 x 24 KB/s
python tests/usb/test_wmp_throughput.py --channels 1 --rate-kbps 100
```

默认每路 20 KB/s（设计目标 8 KB/s 的 2.5 倍），跑 10 秒并逐字节比对。

## test_p2_link.py

前提：

- 假模块模式：`src/config.h` 中 `WL_WMP_USB_UART_ADAPTER=1`（921600、无流控），且波特率与 `--baud` 一致；
- 真实 bridge 模式：`WL_WMP_USB_UART_ADAPTER=0`（3 Mbit/s、CTS/RTS），bridge 运行回环固件；
- UART1（GPIO4/5）接 USB-UART 适配器；
- 适配器端口没有被其他程序占用（串口是独占的）。

```powershell
python tests/usb/test_p2_link.py --adapter COM8 --baud 921600
python tests/usb/test_p2_link.py --no-fake
```

第一种用 PC 假模块，脚本会自动启停它，检查 9 项；`--no-fake` 用于真实 bridge
（3 Mbit/s、硬件流控），只做握手后的扫描/绑定/回显。断线重连脚本无法自动做（bridge
一直供电），需要用 esptool 或复位键重启 bridge 后观察 RP2040 日志。两种情况全部通过
才返回 0。

## test_5ch.py

前提：

- P2 固件已烧录并枚举出 7 个 CDC；
- 已运行 `tools/rename_rp2040_ports.ps1`，端口描述为 `WL Channel1..5`；
- UART1 接有 bridge 或 `tools/fake_module.py`，且 5 路通道已完成绑定（假模块按通道号
  回显）。P2 起通道不再本地回环，没有模块时该测试不会有数据返回。

```powershell
python tests/usb/test_5ch.py
python tests/usb/test_5ch.py --bytes 8192 --rounds 5 --chunk 256
```

退出码 0 表示所有通道的收发字节完全一致。

## dap_host_crash.py

模拟主机在「请求已发出、响应未读」之间崩溃：先做一次正常交换确认会话在跑，再发
一条 `DAP_Info` 请求，不读响应直接退出，响应就留在探针的 IN 端点上。

```powershell
python tests/usb/dap_host_crash.py --request 0001
```

随后 1 s 以上再运行 pyOCD 或其它主机，应当直接可用，不需要 `DAP_RELEASE` 或复位
RP2040；恢复过程见 [bringup.md](../../docs/bringup.md)「异常退出恢复」。
