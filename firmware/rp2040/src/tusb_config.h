#ifndef _WL_TUSB_CONFIG_H_
#define _WL_TUSB_CONFIG_H_

/*
 * TinyUSB device configuration for the RP2040 dev firmware.
 *
 * - One CDC: the USB log port (no UART).
 * - One vendor interface: Raspberry Pi USB reset interface (picotool reboot -u).
 *   Its descriptor lives in usb_descriptors.c; the class driver and the
 *   MS OS 2.0 BOS descriptor are provided by pico_usb_reset.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE)

#define CFG_TUD_CDC             1
#define CFG_TUD_CDC_RX_BUFSIZE  512
#define CFG_TUD_CDC_TX_BUFSIZE  4096
#define CFG_TUD_CDC_EP_BUFSIZE  64

#define CFG_TUD_ENDPOINT0_SIZE  64

#ifdef __cplusplus
}
#endif

#endif
