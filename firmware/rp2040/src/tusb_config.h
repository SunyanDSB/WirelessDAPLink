#ifndef _WL_TUSB_CONFIG_H_
#define _WL_TUSB_CONFIG_H_

/*
 * TinyUSB device configuration for the RP2040 firmware (P1).
 *
 * - 7 CDC: config port, 5 channel ports, 1 log port.
 * - 1 vendor interface for CMSIS-DAP v2 (custom class driver, no CFG_TUD_VENDOR).
 * - 1 vendor reset interface from pico_usb_reset (no endpoints).
 *
 * Endpoint budget: 15 IN / 8 OUT, exactly EP1..EP15 / EP1..EP8.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE)

#define CFG_TUD_CDC 7
#define CFG_TUD_CDC_RX_BUFSIZE 512
#define CFG_TUD_CDC_TX_BUFSIZE 512
#define CFG_TUD_CDC_EP_BUFSIZE 64

#define CFG_TUD_VENDOR 0

#define CFG_TUD_ENDPOINT0_SIZE 64

#ifdef __cplusplus
}
#endif

#endif
