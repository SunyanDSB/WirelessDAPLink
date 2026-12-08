# ESP32-S3 node（远端）

角色：远端单芯片节点。

- ESP-NOW 入网、配对、状态上报
- 串口模式：UART 与目标板收发
- DAP 模式：SWD bit-bang，执行 CMSIS-DAP 命令
- 5 个节点星型连接；DAP 期间串口暂停

## 构建

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/node
idf.py -B /home/dai/build/wl_node set-target esp32s3
idf.py -B /home/dai/build/wl_node build
```
