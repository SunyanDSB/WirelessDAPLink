# ESP32-S3 共享组件

bridge 和 node 共享的 ESP-IDF 组件：

- `wl_protocol`：把仓库根目录 `protocol/include` 注册进 ESP-IDF 头文件路径。
- `wl_espnow`：ESP-NOW 传输、peer 管理、发现/配对。
- `wl_config`：节点 ID、LMK、信道、模式、NVS。
- `wl_ota`：无线升级。

两个工程通过各自 `CMakeLists.txt` 的 `EXTRA_COMPONENT_DIRS` 引用本目录，只维护一份代码。
