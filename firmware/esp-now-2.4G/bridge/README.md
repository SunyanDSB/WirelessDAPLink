# ESP32-S3 bridge（近端）

角色：PC 侧 dongle 的无线芯片。

- 与 RP2040 通过 UART/SPI 通信
- 通过 ESP-NOW 连接最多 5 个远端节点
- 串口：一对多复用
- DAP：选中一个节点后 1:1 隧道传输，期间串口暂停
- 节点发现、配对、状态上报

## 构建

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/bridge
idf.py -B /home/dai/build/wl_bridge set-target esp32s3
idf.py -B /home/dai/build/wl_bridge build
```
