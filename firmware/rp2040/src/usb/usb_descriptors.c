/*
 * USB descriptors for the RP2040 firmware (P1).
 *
 * Layout (16 interfaces):
 *   itf 0/1     CDC  - config port
 *   itf 2..11   CDC  - channel 1..5
 *   itf 12      vendor - CMSIS-DAP v2 (bulk IN/OUT)
 *   itf 13/14   CDC  - log port
 *   itf 15      vendor - Raspberry Pi reset interface (no endpoints)
 *
 * Endpoints: 15 IN / 8 OUT.
 *
 * BOS / MS OS 2.0 carries two function subsets so Windows binds WinUSB to both
 * the DAP interface and the reset interface.
 */

#include <string.h>

#include "tusb.h"
#include "pico/unique_id.h"
#include "pico/usb_reset.h"

#define WL_USB_VID 0x1209 /* pid.codes (development only) */
#define WL_USB_PID 0x0003 /* pid.codes test PID (development only) */

volatile uint32_t g_wl_msos_requests;

enum {
    ITF_CFG = 0,
    ITF_CH1 = 2,
    ITF_CH2 = 4,
    ITF_CH3 = 6,
    ITF_CH4 = 8,
    ITF_CH5 = 10,
    ITF_DAP = 12,
    ITF_LOG = 13,
    ITF_RESET = 15,
    ITF_COUNT = 16,
};

enum {
    STR_LANG = 0,
    STR_MANUFACTURER = 1,
    STR_PRODUCT = 2,
    STR_SERIAL = 3,
    STR_CFG = 4,
    STR_CH1 = 5,
    STR_CH2 = 6,
    STR_CH3 = 7,
    STR_CH4 = 8,
    STR_CH5 = 9,
    STR_DAP = 10,
    STR_LOG = 11,
    STR_RESET = 12,
};

#define EP_CFG_NOTIFY 0x81
#define EP_CFG_OUT 0x01
#define EP_CFG_IN 0x82

#define EP_CH1_NOTIFY 0x83
#define EP_CH1_OUT 0x02
#define EP_CH1_IN 0x84

#define EP_CH2_NOTIFY 0x85
#define EP_CH2_OUT 0x03
#define EP_CH2_IN 0x86

#define EP_CH3_NOTIFY 0x87
#define EP_CH3_OUT 0x04
#define EP_CH3_IN 0x88

#define EP_CH4_NOTIFY 0x89
#define EP_CH4_OUT 0x05
#define EP_CH4_IN 0x8A

#define EP_CH5_NOTIFY 0x8B
#define EP_CH5_OUT 0x06
#define EP_CH5_IN 0x8C

#define EP_DAP_OUT 0x07
#define EP_DAP_IN 0x8D

#define EP_LOG_NOTIFY 0x8E
#define EP_LOG_OUT 0x08
#define EP_LOG_IN 0x8F

#define CDC_NOTIFY_SIZE 8
#define CDC_EP_SIZE 64

#define CONFIG_TOTAL_LEN                                                     \
    (TUD_CONFIG_DESC_LEN + 7u * TUD_CDC_DESC_LEN + TUD_VENDOR_DESC_LEN +     \
     TUD_RPI_RESET_DESC_LEN)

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

    TUD_CDC_DESCRIPTOR(ITF_CFG, STR_CFG, EP_CFG_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CFG_OUT, EP_CFG_IN, CDC_EP_SIZE),

    TUD_CDC_DESCRIPTOR(ITF_CH1, STR_CH1, EP_CH1_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CH1_OUT, EP_CH1_IN, CDC_EP_SIZE),
    TUD_CDC_DESCRIPTOR(ITF_CH2, STR_CH2, EP_CH2_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CH2_OUT, EP_CH2_IN, CDC_EP_SIZE),
    TUD_CDC_DESCRIPTOR(ITF_CH3, STR_CH3, EP_CH3_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CH3_OUT, EP_CH3_IN, CDC_EP_SIZE),
    TUD_CDC_DESCRIPTOR(ITF_CH4, STR_CH4, EP_CH4_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CH4_OUT, EP_CH4_IN, CDC_EP_SIZE),
    TUD_CDC_DESCRIPTOR(ITF_CH5, STR_CH5, EP_CH5_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_CH5_OUT, EP_CH5_IN, CDC_EP_SIZE),

    TUD_VENDOR_DESCRIPTOR(ITF_DAP, STR_DAP, EP_DAP_OUT, EP_DAP_IN, 64),

    TUD_CDC_DESCRIPTOR(ITF_LOG, STR_LOG, EP_LOG_NOTIFY, CDC_NOTIFY_SIZE,
                       EP_LOG_OUT, EP_LOG_IN, CDC_EP_SIZE),

    TUD_RPI_RESET_DESCRIPTOR(ITF_RESET, STR_RESET),
};

_Static_assert(
    sizeof(desc_configuration) ==
        TUD_CONFIG_DESC_LEN + 7u * TUD_CDC_DESC_LEN + TUD_VENDOR_DESC_LEN +
            TUD_RPI_RESET_DESC_LEN,
    "configuration descriptor length mismatch");

/* ------------------------------------------------------------------------- */
/* BOS + MS OS 2.0: DAP (WinUSB + CMSIS-DAP GUID) and reset interface         */
/* ------------------------------------------------------------------------- */

#define MSOS_VENDOR_CODE 1

#define MSOS_DAP_FUNC_LEN (0x08u + 0x14u + 0x84u) /* 0xA0 */
#define MSOS_RESET_FUNC_LEN RPI_RESET_MS_OS_20_DESC_LEN /* 0x9C */
#define MSOS_TOTAL_LEN \
    (0x0Au + 0x08u + MSOS_DAP_FUNC_LEN + MSOS_RESET_FUNC_LEN) /* 0x14E */

#define BOS_TOTAL_LEN (TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN)

static uint8_t const desc_bos[] = {
    TUD_BOS_DESCRIPTOR(BOS_TOTAL_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(MSOS_TOTAL_LEN, MSOS_VENDOR_CODE),
};

static uint8_t const desc_ms_os_20[] = {
    /* Set header */
    U16_TO_U8S_LE(0x000A), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR),
    U32_TO_U8S_LE(0x06030000), U16_TO_U8S_LE(MSOS_TOTAL_LEN),

    /* Configuration subset header: config index 0 (Windows accepts 0 here) */
    U16_TO_U8S_LE(0x0008),
    U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION), 0, 0,
    U16_TO_U8S_LE(MSOS_TOTAL_LEN - 0x0A),

    /* DAP function subset header */
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION),
    ITF_DAP, 0, U16_TO_U8S_LE(MSOS_DAP_FUNC_LEN),

    /* Compatible ID: WINUSB */
    U16_TO_U8S_LE(0x0014), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID),
    'W', 'I', 'N', 'U', 'S', 'B', 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,

    /* Registry property: DeviceInterfaceGUIDs = CMSIS-DAP v2 GUID */
    U16_TO_U8S_LE(0x0084), U16_TO_U8S_LE(MS_OS_20_FEATURE_REG_PROPERTY),
    U16_TO_U8S_LE(0x0007), U16_TO_U8S_LE(0x002A),
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0, 'I', 0, 'n', 0, 't', 0,
    'e', 0, 'r', 0, 'f', 0, 'a', 0, 'c', 0, 'e', 0, 'G', 0, 'U', 0, 'I', 0,
    'D', 0, 's', 0, 0, 0,
    U16_TO_U8S_LE(0x0050),
    '{', 0, 'C', 0, 'D', 0, 'B', 0, '3', 0, 'B', 0, '5', 0, 'A', 0, 'D', 0,
    '-', 0, '2', 0, '9', 0, '3', 0, 'B', 0, '-', 0, '4', 0, '6', 0, '6', 0,
    '3', 0, '-', 0, 'A', 0, 'A', 0, '3', 0, '6', 0, '-', 0, '1', 0, 'A', 0,
    'A', 0, 'E', 0, '4', 0, '6', 0, '4', 0, '6', 0, '3', 0, '7', 0, '7', 0,
    '6', 0, '}', 0, 0, 0, 0, 0,

    /* Reset function subset */
    RPI_RESET_MS_OS_20_DESCRIPTOR(ITF_RESET),
};

_Static_assert(sizeof(desc_bos) == BOS_TOTAL_LEN, "BOS length mismatch");
_Static_assert(sizeof(desc_ms_os_20) == MSOS_TOTAL_LEN,
               "MS OS 2.0 descriptor length mismatch");

uint8_t const *tud_descriptor_device_cb(void) {
    return (uint8_t const *)&desc_device;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_configuration;
}

uint8_t const *tud_descriptor_bos_cb(void) {
    return desc_bos;
}

bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                tusb_control_request_t const *request) {
    if (stage != CONTROL_STAGE_SETUP) {
        return true;
    }
    if (request->bRequest == MSOS_VENDOR_CODE && request->wIndex == 7) {
        g_wl_msos_requests++;
        return tud_control_xfer(rhport, request,
                                (void *)(uintptr_t)desc_ms_os_20,
                                sizeof(desc_ms_os_20));
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Strings                                                                   */
/* ------------------------------------------------------------------------- */

static char serial_str[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
static bool serial_ready;

static char const *const string_desc_arr[] = {
    [STR_LANG] = (const char[]){0x09, 0x04}, /* English (0x0409) */
    [STR_MANUFACTURER] = "WirelessDAPLink",
    [STR_PRODUCT] = "WirelessDAPLink CMSIS-DAP",
    [STR_SERIAL] = serial_str,
    [STR_CFG] = "Config",
    [STR_CH1] = "Channel1",
    [STR_CH2] = "Channel2",
    [STR_CH3] = "Channel3",
    [STR_CH4] = "Channel4",
    [STR_CH5] = "Channel5",
    [STR_DAP] = "CMSIS-DAP v2",
    [STR_LOG] = "Log",
    [STR_RESET] = "Reset",
};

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
