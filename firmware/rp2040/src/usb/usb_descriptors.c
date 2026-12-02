/*
 * USB descriptors for the RP2040 dev firmware.
 *
 * Layout:
 *   interface 0/1  CDC  - USB log port
 *   interface 2    vendor - Raspberry Pi USB reset interface (no endpoints)
 *
 * The BOS / MS OS 2.0 descriptor is provided by pico_usb_reset; do not define
 * tud_descriptor_bos_cb here.
 */

#include <string.h>

#include "tusb.h"
#include "pico/unique_id.h"
#include "pico/usb_reset.h"

#define WL_USB_VID 0x1209  /* pid.codes (development only) */
#define WL_USB_PID 0x0001  /* pid.codes test PID (development only) */

enum {
    ITF_CDC = 0,
    ITF_CDC_DATA = 1,
    ITF_RESET = 2,
    ITF_COUNT = 3,
};

enum {
    STR_LANG = 0,
    STR_MANUFACTURER = 1,
    STR_PRODUCT = 2,
    STR_SERIAL = 3,
    STR_CDC = 4,
    STR_RESET = 5,
};

#define EP_CDC_NOTIFY 0x81
#define EP_CDC_OUT    0x01
#define EP_CDC_IN     0x82

#define CDC_NOTIFY_SIZE 8
#define CDC_EP_SIZE 64

#define CONFIG_TOTAL_LEN \
    (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_RPI_RESET_DESC_LEN)

static tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0210, /* BOS + MS OS 2.0 */
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = WL_USB_VID,
    .idProduct = WL_USB_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = STR_MANUFACTURER,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

static uint8_t const desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_TOTAL_LEN, 0x00, 500),
    TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, EP_CDC_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CDC_OUT, EP_CDC_IN, CDC_EP_SIZE),
    TUD_RPI_RESET_DESCRIPTOR(ITF_RESET, STR_RESET),
};

_Static_assert(sizeof(desc_configuration) == CONFIG_TOTAL_LEN,
               "configuration descriptor length mismatch");

static char serial_str[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
static bool serial_ready;

static char const *const string_desc_arr[] = {
    [STR_LANG] = (const char[]){0x09, 0x04}, /* English (0x0409) */
    [STR_MANUFACTURER] = "WirelessDAPLink",
    [STR_PRODUCT] = "WirelessDAPLink Dev",
    [STR_SERIAL] = serial_str,
    [STR_CDC] = "Log",
    [STR_RESET] = "Reset",
};

uint8_t const *tud_descriptor_device_cb(void) {
    return (uint8_t const *)&desc_device;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_configuration;
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;

    static uint16_t desc_str[32];
    uint8_t chr_count;

    if (index == STR_LANG) {
        memcpy(&desc_str[1], string_desc_arr[STR_LANG], 2);
        chr_count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) {
            return NULL;
        }
        if (index == STR_SERIAL && !serial_ready) {
            pico_get_unique_board_id_string(serial_str, sizeof(serial_str));
            serial_ready = true;
        }
        char const *str = string_desc_arr[index];
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 31) {
            chr_count = 31;
        }
        for (uint8_t i = 0; i < chr_count; i++) {
            desc_str[1 + i] = (uint8_t)str[i];
        }
    }

    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return desc_str;
}
