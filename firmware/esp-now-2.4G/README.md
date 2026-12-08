# ESP-NOW 2.4 GHz 固件（ESP32-S3）

两个独立的 ESP-IDF 工程，共享 `components/`：

- `bridge/`：近端无线桥，接 RP2040，负责 ESP-NOW 链路。
- `node/`：远端单芯片节点，ESP-NOW + SWD + UART。

## 环境

- WSL2 + ESP-IDF v5.5.4（EIM 安装，路径 `/home/dai/esp/v5.5.4/esp-idf`）
- 目标：`esp32s3`
- 建议把 build 目录放在 WSL 的 ext4 文件系统中

## 构建示例

```bash
. /home/dai/.espressif/tools/activate_idf_v5.5.4.sh
export IDF_PATH=/home/dai/esp/v5.5.4/esp-idf
export IDF_PYTHON_ENV_PATH=/home/dai/.espressif/tools/python/v5.5.4/venv
export IDF_TOOLS_PATH=/home/dai/.espressif/tools
cd /mnt/d/Code/WirelessDAPLink/firmware/esp-now-2.4G/bridge
idf.py -B /home/dai/build/wl_bridge set-target esp32s3
idf.py -B /home/dai/build/wl_bridge build
```

`node` 同理，使用 `/home/dai/build/wl_node`。

> EIM 0.18 的激活脚本会定义 `idf.py` 并扩展 PATH，但不会导出 `IDF_PATH`；所以上面显式 export 了 `IDF_PATH`、`IDF_PYTHON_ENV_PATH` 和 `IDF_TOOLS_PATH`。


## 烧录

优先用 usbipd 把 ESP32-S3 的 USB 设备转发到 WSL，然后：

```bash
idf.py -B /home/dai/build/wl_node -p /dev/ttyACM0 flash monitor
```

也可以只在 WSL 构建，在 Windows 用 esptool 烧录 build 目录里的 `.bin`。

## clangd

两个工程都配置为使用 ESP-IDF 自带的 clangd：

- clangd：`/home/dai/.espressif/tools/esp-clang/esp-19.1.2_20250312/esp-clang/bin/clangd`
- bridge：`--compile-commands-dir=/home/dai/build/wl_bridge`
- node：`--compile-commands-dir=/home/dai/build/wl_node`

`firmware/esp-now-2.4G/.clangd` 移除了几个 GCC 专有参数（`-fno-shrink-wrap` 等），否则 clangd 会报 `drv_unknown_argument`。

> 这些配置使用 Linux 路径和 Linux 版 clangd，必须在 **Remote-WSL** 窗口中打开 bridge/node 才能生效；Windows 窗口里 clangd 会找不到该可执行文件。
