# firmware

三个独立构建工程：

- `rp2040/`：Pico SDK，Windows 原生构建。
- `esp-now-2.4G/bridge/`：ESP-IDF，WSL 构建。
- `esp-now-2.4G/node/`：ESP-IDF，WSL 构建。

`esp-now-2.4G/components/` 是 bridge 和 node 共享的 ESP-IDF 组件。
