# firmware

三个独立构建工程：

- `rp2040/`：Pico SDK，Windows 原生构建。
- `esp32s3/bridge/`：ESP-IDF，WSL 构建。
- `esp32s3/node/`：ESP-IDF，WSL 构建。

`esp32s3/components/` 是 bridge 和 node 共享的 ESP-IDF 组件。
