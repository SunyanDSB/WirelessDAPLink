# USB 测试

这些脚本只用于验证 USB 侧行为，不参与固件业务逻辑。

| 脚本 | 用途 |
|---|---|
| `test_5ch.py` | 5 路通道同时收发回环，校验字节一致性与吞吐 |

## test_5ch.py

前提：

- P1 固件已烧录并枚举出 7 个 CDC；
- 已运行 `tools/rename_rp2040_ports.ps1`，端口描述为 `WL Channel1..5`；
- 通道处于 P1 回环模式。

```powershell
python tests/usb/test_5ch.py
python tests/usb/test_5ch.py --bytes 8192 --rounds 5 --chunk 256
```

退出码 0 表示所有通道的收发字节完全一致。
