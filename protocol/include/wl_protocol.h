#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WL_PROTOCOL_VERSION 0x0001u

/*
 * TODO: 定义 RP2040 <-> ESP32-S3 以及 ESP-NOW 链路上的公共帧格式：
 * - 帧头/版本/类型
 * - 节点 ID、目标 ID
 * - 序号、负载长度、校验
 * - 串口、DAP、控制、OTA 消息
 */

#ifdef __cplusplus
}
#endif
