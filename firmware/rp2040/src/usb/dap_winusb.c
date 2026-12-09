#include "usb/dap_winusb.h"

#include "tusb.h"
#include "pico/time.h"
#include "pico/usb_reset.h" /* usbd_pvt + reset class driver functions */
#include "dap/dap_session.h"
#include "log/wl_log.h"

#define DAP_EP_OUT 0x07
#define DAP_EP_IN 0x8D
#define DAP_PACKET_SIZE 256

static uint8_t s_rx[DAP_PACKET_SIZE];
static uint8_t s_tx[DAP_PACKET_SIZE];
static bool s_tx_busy;
static uint32_t s_tx_start_ms;
static bool s_rx_armed;

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

/* Keep the OUT endpoint armed ourselves: a usb reset or a failed arm at open
 * time otherwise leaves the DAP interface silent until the next plug. */
static void arm_out(void) {
    if (!s_rx_armed && tud_ready()) {
        s_rx_armed = usbd_edpt_xfer(0, DAP_EP_OUT, s_rx, sizeof(s_rx));
    }
}

void dap_winusb_poll(void) {
    arm_out();
}

static void dap_init(void) {
}

static void dap_reset(uint8_t rhport) {
    (void)rhport;
    s_tx_busy = false;
    s_rx_armed = false;
    /* The host went away (re-enumeration, replug or reconnect): the session
     * it owned is stale. Stop it so the next host starts clean. */
    dap_session_on_host_reset();
}

static uint16_t dap_open(uint8_t rhport, tusb_desc_interface_t const *itf,
                         uint16_t max_len) {
    if (itf->bInterfaceClass != TUSB_CLASS_VENDOR_SPECIFIC ||
        itf->bInterfaceSubClass != 0 || itf->bInterfaceProtocol != 0) {
        return 0;
    }

    uint8_t const *p = (uint8_t const *)itf;
    uint8_t const *end = p + max_len;
    uint8_t found = 0;

    while (found < itf->bNumEndpoints) {
        if (p + 2 > end) {
            return 0;
        }
        if (tu_desc_type(p) == TUSB_DESC_ENDPOINT) {
            tusb_desc_endpoint_t const *ep = (tusb_desc_endpoint_t const *)p;
            if (!usbd_edpt_open(rhport, ep)) {
                return 0;
            }
            found++;
        }
        uint8_t len = p[0];
        if (len == 0) {
            return 0;
        }
        p += len;
    }

    /* Arm the first OUT transfer; it is re-armed after every completion. */
    s_rx_armed = false;
    arm_out();
    WL_LOGD("dap", "interface %u opened", (unsigned)itf->bInterfaceNumber);
    return (uint16_t)(p - (uint8_t const *)itf);
}

static bool dap_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                tusb_control_request_t const *request) {
    (void)rhport;

    /* The host resets a pipe when its handle closes; the stack drops the
     * transfer we had armed, so forget our copy of that state. */
    if (stage == CONTROL_STAGE_SETUP &&
        request->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        request->bRequest == TUSB_REQ_CLEAR_FEATURE &&
        request->wValue == TUSB_REQ_FEATURE_EDPT_HALT) {
        uint8_t ep_addr = tu_u16_low(request->wIndex);

        if (ep_addr == DAP_EP_OUT) {
            s_rx_armed = false; /* arm_out() re-arms it */
        } else if (ep_addr == DAP_EP_IN) {
            s_tx_busy = false; /* queued response was discarded */
        }
    }
    return false;
}

static bool dap_xfer_cb(uint8_t rhport, uint8_t ep_addr,
                        xfer_result_t result, uint32_t xferred_bytes) {
    (void)xferred_bytes;

    if (ep_addr == DAP_EP_OUT) {
        s_rx_armed = false;
        if (result == XFER_RESULT_SUCCESS && xferred_bytes != 0) {
            dap_session_on_usb_packet(s_rx, (uint16_t)xferred_bytes);
        }
        arm_out();
    } else if (ep_addr == DAP_EP_IN) {
        s_tx_busy = false;
    }
    return true;
}

static usbd_class_driver_t const s_app_drivers[] = {
    {
        .name = "DAP",
        .init = dap_init,
        .deinit = NULL,
        .reset = dap_reset,
        .open = dap_open,
        .control_xfer_cb = dap_control_xfer_cb,
        .xfer_cb = dap_xfer_cb,
        .sof = NULL,
    },
    {
        .name = "RESET",
        .init = usb_reset_interface_init,
        .deinit = NULL,
        .reset = usb_reset_interface_reset,
        .open = usb_reset_interface_open,
        .control_xfer_cb = usb_reset_interface_control_xfer_cb,
        .xfer_cb = usb_reset_interface_xfer_cb,
        .sof = NULL,
    },
};

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count) {
    if (driver_count != NULL) {
        *driver_count =
            (uint8_t)(sizeof(s_app_drivers) / sizeof(s_app_drivers[0]));
    }
    return s_app_drivers;
}

bool dap_winusb_tx_ready(void) {
    return tud_ready() && !s_tx_busy;
}

bool dap_winusb_tx_stale(uint32_t ms) {
    if (!s_tx_busy) {
        return false;
    }
    return (uint32_t)(now_ms() - s_tx_start_ms) >= ms;
}

void dap_winusb_abort_tx(void) {
    if (!s_tx_busy || !tud_ready()) {
        s_tx_busy = false;
        return;
    }
    /* The stall drops the queued payload from the endpoint buffer; clearing
     * it right away leaves the endpoint usable for the new host. The stall
     * window is microseconds and happens before the new host reads. */
    usbd_edpt_stall(0, DAP_EP_IN);
    usbd_edpt_clear_stall(0, DAP_EP_IN);
    s_tx_busy = false;
}

bool dap_winusb_write(const uint8_t *data, uint16_t len) {
    if (data == NULL || len == 0 || len > DAP_PACKET_SIZE) {
        return false;
    }
    if (!dap_winusb_tx_ready()) {
        return false;
    }
    memcpy(s_tx, data, len);
    if (!usbd_edpt_xfer(0, DAP_EP_IN, s_tx, len)) {
        return false;
    }
    s_tx_busy = true;
    s_tx_start_ms = now_ms();
    return true;
}
