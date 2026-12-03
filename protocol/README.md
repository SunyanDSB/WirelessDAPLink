# protocol

RP2040、bridge、node 与主机单测共享的协议定义。

- C11 头文件 + `src/wl_wmp.c` 实现，**不依赖 Pico SDK / ESP-IDF**
- 通过相对路径被 `firmware/rp2040`、ESP-IDF `wl_protocol` 组件和 `tests/protocol` 引用
- 帧格式与字段定义见 [docs/protocol.md](../docs/protocol.md)

## 文件

| 文件 | 内容 |
|---|---|
| `include/wl_types.h` | 版本、状态码、消息类型、profile、能力位 |
| `include/wl_wmp.h` | WMP 帧格式、结构体与函数声明 |
| `include/wl_cfg.h` | 配置口命令、ACK 状态、参数 ID |
| `include/wl_protocol.h` | 汇总头文件 |
| `src/wl_wmp.c` | 帧编解码、流式解析、地址编解码、HELLO、TLV 的实现 |

> 三份固件都必须把 `protocol/src/wl_wmp.c` 加进各自工程；只包含头文件会缺符号。

## 用法

组帧：

```c
uint8_t buf[WL_WMP_MAX_FRAME];
size_t n = wl_frame_encode(buf, sizeof buf, WL_WMP_VER, WL_TYPE_SERIAL_DOWN,
                           WL_ADDR_HOST, WL_ADDR_NODE(1), seq, data, len);
```

解析（UART DMA 块喂入，逐帧取出）：

```c
wl_parser_t parser;
wl_frame_t frame;
wl_parser_init(&parser);

wl_parser_feed(&parser, chunk, chunk_len);
while (wl_parser_next(&parser, &frame) == 1) {
    handle(frame.type, frame.src, frame.payload, frame.len);
}
```

HELLO：

```c
wl_hello_t hello = { ... };
uint8_t payload[WL_HELLO_SIZE];
wl_hello_encode(payload, sizeof payload, &hello);
```

## 注意

- `wl_frame_t` 自带 1024 B 载荷副本，`wl_parser_t` 另有 1036 B 缓存；
  两者都应放静态区或足够大的任务栈（≥ 4 KB）。
- 解析器按字节重同步：CRC 失败或 `LEN` 越界时只丢 1 字节，不会清空整个缓存。
- 配置口是**大端**，WMP 是**小端**，不要混用。

## 单测

```bash
cmake -S tests -B tests/build
cmake --build tests/build
cd tests/build && ctest --output-on-failure
```
