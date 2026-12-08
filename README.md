# WirelessDAPLink

无线 DAPLink + 一对多无线串口工具，双芯片架构。

> 当前状态：**工程骨架**。只包含目录、构建入口、共享头文件和占位接口，尚未实现具体功能。

## 架构

| 角色 | 硬件 | 说明 |
|---|---|---|
| 近端主控 | RP2040 | USB 复合设备：CMSIS-DAP + 5 路虚拟串口 |
| 近端无线 | ESP32-S3 | 与 RP2040 通过 UART/SPI 连接，负责 ESP-NOW 链路 |
| 远端节点 | ESP32-S3（单芯片） | ESP-NOW + SWD + UART，最多 5 个 |

- 串口：一对多，5 个远端可同时通信。
- DAP：一对一，选中一个远端；DAP 运行期间无线串口暂停。

## 目录结构

```
firmware/
  rp2040/                近端主控，Pico SDK CMake 工程
  esp-now-2.4G/          ESP-NOW 2.4 GHz 无线链路（ESP32-S3）
    bridge/              近端桥，ESP-IDF 工程
    node/                远端节点，ESP-IDF 工程
    components/          两个 ESP-IDF 工程共享的组件
protocol/                RP2040 与 ESP32-S3 共享的协议头
host/                    PC 侧工具
hardware/                引脚表、原理图/PCB 说明
docs/                    架构、协议、上电调试
tools/                   辅助脚本
```

## 构建环境

- **RP2040**：Windows + Pico SDK 2.3.1 + Pico VS Code 扩展。打开 `firmware/rp2040`。
- **ESP32-S3**：WSL + ESP-IDF v5.5.4（EIM 安装）。分别打开 `firmware/esp-now-2.4G/bridge` 和 `firmware/esp-now-2.4G/node`，build 目录建议放在 WSL 的 ext4 文件系统。
- 三个工程使用独立窗口，不要合并成一个多根构建工作区。

## 文档

- [架构说明](docs/architecture.md)
- [三份固件的执行计划](docs/plan.md)
  - [RP2040 固件计划](docs/plan-rp2040.md)
  - [bridge 固件计划](docs/plan-bridge.md)
  - [node 固件计划](docs/plan-node.md)
- [协议草图](docs/protocol.md)
- [帧协议详解](docs/frame-protocol.md)
- [上电与联调步骤](docs/bringup.md)
- [工程协作规则](CLAUDE.md)
