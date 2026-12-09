#ifndef WL_CONFIG_H
#define WL_CONFIG_H

/*
 * RP2040 firmware configuration.
 *
 * This is the single place for board and link tunables. Change values here and
 * rebuild; there are no matching CMake options any more.
 *
 * The ESP32-S3 bridge is an ESP-IDF project and keeps using menuconfig
 * (firmware/esp-now-2.4G/bridge/main/Kconfig.projbuild).
 *
 * Protocol constants (frame layout, message types, limits shared with the
 * bridge and the host) stay in protocol/include and must not be changed here.
 */

/* ---- WMP UART link --------------------------------------------------- */

/*
 * Peer under test:
 *   0 = wireless bridge: 3 Mbit/s, CTS/RTS hardware flow control
 *   1 = USB-UART adapter: 921600, no flow control (bring-up only)
 */
#define WL_WMP_USB_UART_ADAPTER 0

#if WL_WMP_USB_UART_ADAPTER
#define WL_WMP_BAUD 921600
#define WL_WMP_FLOW 0
#else
#define WL_WMP_BAUD 5000000
#define WL_WMP_FLOW 1
#endif

#define WL_WMP_UART_TX_PIN 4
#define WL_WMP_UART_RX_PIN 5
#define WL_WMP_UART_CTS_PIN 6
#define WL_WMP_UART_RTS_PIN 7

/* ---- WMP transport and queues ---------------------------------------- */

/* DMA receive buffer; must hold any fragment the parser can see. */
#define WL_WMP_RX_CHUNK 1024u
/* UART transmit ring, bytes. */
#define WL_WMP_TX_RING 4096u
/* Queued SERIAL_DOWN frames, bytes (2-byte length prefix per frame). */
#define WL_WMP_SERIAL_QUEUE 4096u
/* Payload cap for one SERIAL_DOWN frame. */
#define WL_WMP_SERIAL_CHUNK_MAX 512u
/* High-priority control frames (HELLO, discover/bind requests). */
#define WL_WMP_CTRL_DEPTH 2u

/* Handshake: fast retries after boot, then a slow retry. */
#define WL_WMP_HELLO_FAST_MS 500u
#define WL_WMP_HELLO_FAST_TRIES 3u
#define WL_WMP_HELLO_SLOW_MS 1000u

/* Fallbacks used until the module's HELLO reports its own values. */
#define WL_WMP_DEFAULT_LINK_TIMEOUT_MS 1500u
#define WL_WMP_DEFAULT_STATUS_PERIOD_MS 1000u

/* Clamp for the computed module-loss deadline. */
#define WL_WMP_LINK_TIMEOUT_MIN_MS 100u
#define WL_WMP_LINK_TIMEOUT_MAX_MS 60000u

/* ---- USB CDC ---------------------------------------------------------- */

/* Per-channel rings: USB -> link and link -> USB. */
#define WL_CDC_CH_RX_RING 4096u
#define WL_CDC_CH_TX_RING 8192u

/* ---- Configuration port ---------------------------------------------- */

/* Reply timeout for forwarded SCAN/BIND/UNBIND requests. */
#define WL_CFG_REQ_TIMEOUT_MS 2000u

/* ---- USB identity ----------------------------------------------------- */

/* Development IDs from pid.codes; replace with production IDs before release. */
#define WL_USB_VID 0x1209
#define WL_USB_PID 0x0003

/* ---- Logging ---------------------------------------------------------- */

/* 0 none, 1 error, 2 warn, 3 info, 4 debug. */
#define WL_LOG_LEVEL 3
/* Longest single log line, including format expansion. */
#define WL_LOG_LINE_MAX 160u

#endif
