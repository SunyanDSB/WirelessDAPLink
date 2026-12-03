# tools

辅助脚本目录。

| 脚本 | 用途 |
|---|---|
| `flash_rp2040.ps1` | 1200-baud 复位 + 复制 UF2，免按键烧录 |
| `rename_rp2040_ports.ps1` | 给 WirelessDAPLink 的 USB 接口设置有辨识度的 FriendlyName |

## rename_rp2040_ports.ps1

Windows 默认把所有 CDC 都显示成「USB 串行设备 (COMx)」。脚本会提权（UAC）并把每个接口改成：

```
WL Config (COM52)
WL Channel1 (COM51)
WL Channel2 (COM46)
WL Channel3 (COM50)
WL Channel4 (COM47)
WL Channel5 (COM49)
WL Log (COM48)
WL CMSIS-DAP
WL Reset
```

- 名称来自 USB 接口字符串（`iInterface`）和 Windows 分配的 COM 号。
- 重新插拔、换 PID 或驱动重装后需要再运行一次。
- 只改 FriendlyName，不改 COM 号，也不影响设备功能。
