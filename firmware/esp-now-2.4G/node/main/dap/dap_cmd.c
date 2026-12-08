#include "dap/dap_cmd.h"

#include <stdbool.h>
#include <string.h>

#include "esp_mac.h"
#include "esp_rom_sys.h"
#include "esp_log.h"

#include "swd/swd_bitbang.h"
#include "swd/swd_dp_ap.h"
#include "wl_wmp.h"

/* CMSIS-DAP command IDs. */
#define DAP_ID_INFO 0x00u
#define DAP_ID_HOST_STATUS 0x01u
#define DAP_ID_CONNECT 0x02u
#define DAP_ID_DISCONNECT 0x03u
#define DAP_ID_TRANSFER_CONFIGURE 0x04u
#define DAP_ID_TRANSFER 0x05u
#define DAP_ID_TRANSFER_BLOCK 0x06u
#define DAP_ID_TRANSFER_ABORT 0x07u
#define DAP_ID_WRITE_ABORT 0x08u
#define DAP_ID_DELAY 0x09u
#define DAP_ID_RESET_TARGET 0x0Au
#define DAP_ID_SWJ_PINS 0x10u
#define DAP_ID_SWJ_CLOCK 0x11u
#define DAP_ID_SWJ_SEQUENCE 0x12u
#define DAP_ID_SWD_CONFIGURE 0x13u
#define DAP_ID_SWD_SEQUENCE 0x1Du
#define DAP_ID_UNSUPPORTED 0xFFu

/* Info IDs. */
#define DAP_INFO_VENDOR 0x01u
#define DAP_INFO_PRODUCT 0x02u
#define DAP_INFO_SERIAL 0x03u
#define DAP_INFO_FW_VERSION 0x04u
#define DAP_INFO_DEVICE_VENDOR 0x09u
#define DAP_INFO_DEVICE_NAME 0x0Au
#define DAP_INFO_BOARD_VENDOR 0x0Bu
#define DAP_INFO_BOARD_NAME 0x0Cu
#define DAP_INFO_CAPABILITIES 0xF0u
#define DAP_INFO_PACKET_COUNT 0xFEu
#define DAP_INFO_PACKET_SIZE 0xFFu

/* DAP_Capabilities: SWD only. */
#define DAP_CAP_SWD 0x01u

/* AP register addresses (A[3:2] bits of the request byte). */
#define AP_ADDR_CSW 0x00u
#define AP_ADDR_TAR 0x04u
#define AP_ADDR_DRW 0x0Cu

/* DP register addresses. */
#define DP_ADDR_ABORT 0x00u
#define DP_ADDR_RDBUFF 0x0Cu

static uint32_t s_tar;
static uint32_t s_match_retries;

static const char s_vendor[] = "WirelessDAPLink";
static const char s_product[] = "WirelessDAPLink Node";
static const char s_fw_version[] = "1.0.0";
static const char s_device_vendor[] = "Espressif";
static const char s_device_name[] = "ESP32-S3";
static const char s_board_vendor[] = "WirelessDAPLink";
static const char s_board_name[] = "Node";
static char s_serial[13];
static bool s_serial_ready;

void dap_cmd_reset(void)
{
    s_tar = 0;
    s_match_retries = 0;
    swd_bitbang_set_idle_clocks(0);
    swd_bitbang_set_turnaround(1);
}

static const char *serial_string(void)
{
    static const char hex[] = "0123456789ABCDEF";
    uint8_t mac[6];

    if (!s_serial_ready) {
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
            memset(mac, 0, sizeof(mac));
        }
        for (int i = 0; i < 6; i++) {
            s_serial[i * 2] = hex[mac[i] >> 4];
            s_serial[i * 2 + 1] = hex[mac[i] & 0x0Fu];
        }
        s_serial[12] = '\0';
        s_serial_ready = true;
    }
    return s_serial;
}

static size_t info_string(uint8_t *rsp, size_t rsp_max, const char *str)
{
    size_t len = strlen(str);

    if (len > rsp_max - 2u) {
        len = rsp_max - 2u;
    }
    rsp[0] = DAP_ID_INFO;
    rsp[1] = (uint8_t)len;
    memcpy(rsp + 2, str, len);
    return 2u + len;
}

static size_t dap_info(const uint8_t *req, size_t req_len, uint8_t *rsp,
                       size_t rsp_max)
{
    if (req_len < 2u || rsp_max < 2u) {
        return 0;
    }

    switch (req[1]) {
    case DAP_INFO_VENDOR:
        return info_string(rsp, rsp_max, s_vendor);
    case DAP_INFO_PRODUCT:
        return info_string(rsp, rsp_max, s_product);
    case DAP_INFO_SERIAL:
        return info_string(rsp, rsp_max, serial_string());
    case DAP_INFO_FW_VERSION:
        return info_string(rsp, rsp_max, s_fw_version);
    case DAP_INFO_DEVICE_VENDOR:
        return info_string(rsp, rsp_max, s_device_vendor);
    case DAP_INFO_DEVICE_NAME:
        return info_string(rsp, rsp_max, s_device_name);
    case DAP_INFO_BOARD_VENDOR:
        return info_string(rsp, rsp_max, s_board_vendor);
    case DAP_INFO_BOARD_NAME:
        return info_string(rsp, rsp_max, s_board_name);
    case DAP_INFO_CAPABILITIES:
        rsp[0] = DAP_ID_INFO;
        rsp[1] = 1;
        rsp[2] = DAP_CAP_SWD;
        return 3;
    case DAP_INFO_PACKET_COUNT:
        rsp[0] = DAP_ID_INFO;
        rsp[1] = 1;
        rsp[2] = DAP_PACKET_COUNT;
        return 3;
    case DAP_INFO_PACKET_SIZE:
        rsp[0] = DAP_ID_INFO;
        rsp[1] = 2;
        wl_put_u16le(rsp + 2, DAP_PACKET_SIZE);
        return 4;
    default:
        rsp[0] = DAP_ID_INFO;
        rsp[1] = 0;
        return 2;
    }
}

static size_t dap_host_status(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    (void)req;
    (void)req_len;
    rsp[0] = DAP_ID_HOST_STATUS;
    rsp[1] = 0; /* request accepted */
    return 2;
}

static size_t dap_connect(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    if (req_len < 2u) {
        return 0;
    }

    /* Port: 0 default, 1 SWD, 2 JTAG. The response byte reports the port
     * that was actually selected, 0 on failure. */
    uint8_t port = req[1];
    rsp[0] = DAP_ID_CONNECT;
    rsp[1] = 0;
    if (port != 0 && port != 1) {
        return 2;
    }
    if (swd_connect(NULL) == 0) {
        /* Power up the debug domain and select AP0 so the first AP write
         * from the host does not hit a half-initialised DP. */
        (void)swd_ap_init();
        rsp[1] = 1;
    }
    return 2;
}

static size_t dap_disconnect(uint8_t *rsp)
{
    dap_cmd_reset();
    rsp[0] = DAP_ID_DISCONNECT;
    rsp[1] = 0;
    return 2;
}

static size_t dap_transfer_configure(const uint8_t *req, size_t req_len,
                                     uint8_t *rsp)
{
    if (req_len < 6u) {
        return 0;
    }

    uint16_t wait_retries = wl_get_u16le(req + 2);
    s_match_retries = wl_get_u16le(req + 4);
    swd_bitbang_set_idle_clocks(req[1]);
    swd_set_retries(wait_retries);
    rsp[0] = DAP_ID_TRANSFER_CONFIGURE;
    rsp[1] = 0;
    return 2;
}

static uint8_t xfer_status(int rc)
{
    switch (rc) {
    case 0:
        return DAP_TRANSFER_OK;
    case -1:
        return DAP_TRANSFER_WAIT;
    case -3:
        return DAP_TRANSFER_FAULT;
    default:
        return DAP_TRANSFER_ERROR;
    }
}

/* AP writes are posted; the next AP access completes them. */

/* DAP_Transfer: [0]=cmd [1]=index [2]=count, then per request:
 * request byte | value (write) | match value (match) | mask (match mask).
 * Response (CMSIS-DAP v2): [0]=cmd [1]=count [2]=transfer response, then the
 * read data (4 B each) or the match result byte; there is no request echo. */
static size_t dap_transfer(const uint8_t *req, size_t req_len, uint8_t *rsp,
                           size_t rsp_max)
{
    if (req_len < 3u || rsp_max < 3u) {
        return 0;
    }

    uint8_t want = req[2];
    size_t in = 3;
    size_t out = 3;
    uint8_t done = 0;
    uint8_t status = DAP_TRANSFER_OK;
    bool wrote_ap = false;

    rsp[0] = DAP_ID_TRANSFER;

    for (uint8_t i = 0; i < want; i++) {
        if (in >= req_len) {
            break;
        }
        uint8_t r = req[in++];
        bool ap = (r & 0x01u) != 0;
        bool rnw = (r & 0x02u) != 0;
        bool match = rnw && (r & 0x10u) != 0;
        bool match_mask = match && (r & 0x20u) != 0;
        uint8_t addr = (uint8_t)(r & 0x0Cu);
        uint32_t value = 0;
        uint32_t mask = 0xFFFFFFFFu;

        if (!rnw || match) {
            if (in + 4u > req_len) {
                break;
            }
            value = wl_get_u32le(req + in);
            in += 4;
        }
        if (match_mask) {
            if (in + 4u > req_len) {
                break;
            }
            mask = wl_get_u32le(req + in);
            in += 4;
        }

        size_t need = rnw ? (match ? 1u : 4u) : 0u;
        if (out + need > rsp_max) {
            break;
        }

        int rc;
        uint32_t rd = 0;

        if (rnw && match) {
            /* Match transfers may be retried: the target may need a few
             * polls before the value appears. */
            bool hit = false;
            rc = 0;
            for (uint32_t t = 0; t <= s_match_retries; t++) {
                rc = ap ? swd_ap_read(addr, &rd) : swd_dp_read(addr, &rd);
                if (rc == 0 && ap) {
                    rc = swd_ap_read(addr, &rd); /* AP reads are posted */
                }
                if (rc != 0) {
                    break;
                }
                hit = (rd & mask) == (value & mask);
                if (hit) {
                    break;
                }
            }
            if (rc != 0) {
                status = xfer_status(rc);
                break;
            }
            rsp[out++] = hit ? 1u : 0u;
            done++;
            if (!hit) {
                status = (uint8_t)(DAP_TRANSFER_OK | DAP_TRANSFER_MISMATCH);
                break;
            }
            continue;
        }

        if (rnw) {
            if (ap) {
                /* AP reads are posted and the first access after an AP write
                 * is rejected; a DP RDBUFF read absorbs that and leaves the
                 * pipeline ready, then one discarded AP read completes the
                 * previous posted result. */
                uint32_t dummy = 0;
                (void)swd_dp_read(0x04u, &dummy); /* CTRL/STAT */
                (void)swd_ap_read(addr, &rd);
                rc = swd_ap_read(addr, &rd);
            } else {
                rc = swd_dp_read(addr, &rd);
            }
            if (rc == 0 && ap) {
                ESP_LOGD("dap", "apr %x=%08lx", addr, (unsigned long)rd);
            } else if (rc != 0) {
                ESP_LOGW("dap", "apr %x rc %d ack %lu", addr, rc,
                         (unsigned long)swd_last_ack());
            }
        } else {
            if (ap) {
                /* Same wake-up as for reads: the first AP access after a
                 * posted AP write is rejected, a DP read absorbs it. */
                uint32_t dummy = 0;
                (void)swd_dp_read(0x04u, &dummy);
                rc = swd_ap_write(addr, value);
            } else {
                rc = swd_dp_write(addr, value);
            }
            if (rc == 0 && ap) {
                ESP_LOGD("dap", "apw %x=%08lx", addr, (unsigned long)value);
            } else if (rc == 0 && !ap) {
                ESP_LOGD("dap", "dpw %x=%08lx", addr, (unsigned long)value);
            }
        }
        if (rc != 0) {
            status = xfer_status(rc);
            break; /* wait/fault/protocol: stop, done stays */
        }

        if (rnw) {
            wl_put_u32le(rsp + out, rd);
            out += 4;
        } else if (ap && addr == AP_ADDR_TAR) {
            s_tar = value;
        }
        if (ap && !rnw) {
            wrote_ap = true;
        }
        done++;
    }

    /* AP writes are posted; complete the last one so the next AP access from
     * the host does not see the intermediate state. */
    /* AP writes are posted; the host's next access completes them. */

    rsp[1] = done;
    rsp[2] = status;
    return out;
}

/* DAP_TransferBlock: [1]=index [2..3]=count LE [4]=request.
 * Response: [0]=cmd [1..2]=count LE [3]=status, then data.
 * AP blocks use 32-bit auto-increment through the TAR written earlier; DP
 * blocks are single-register repeated accesses (pyOCD reads DP IDR this way
 * while connecting). */
static size_t dap_transfer_block(const uint8_t *req, size_t req_len,
                                 uint8_t *rsp, size_t rsp_max)
{
    if (req_len < 5u || rsp_max < 4u) {
        return 0;
    }

    uint16_t count = wl_get_u16le(req + 2);
    uint8_t r = req[4];
    bool ap = (r & 0x01u) != 0;
    bool rnw = (r & 0x02u) != 0;
    uint8_t addr = (uint8_t)(r & 0x0Cu);

    rsp[0] = DAP_ID_TRANSFER_BLOCK;
    rsp[1] = 0;
    rsp[2] = 0;
    rsp[3] = DAP_TRANSFER_ERROR;

    if ((r & 0x30u) != 0) {
        return 4; /* match transfers are not supported */
    }
    if (count == 0) {
        rsp[3] = DAP_TRANSFER_OK;
        return 4;
    }

    if (rnw) {
        size_t words = count;
        if (4u + words * 4u > rsp_max) {
            words = (rsp_max - 4u) / 4u;
        }
        if (words == 0) {
            return 4;
        }

        size_t done = 0;
        int rc = 0;
        if (ap) {
            uint32_t dummy = 0;
            (void)swd_dp_read(0x04u, &dummy);
            rc = swd_mem_read(s_tar, rsp + 4, words * 4u);
            done = rc == 0 ? words : 0;
            if (rc == 0) {
                s_tar += (uint32_t)(words * 4u);
            } else {
                ESP_LOGW("dap", "block read 0x%08lx x %u failed rc %d",
                         (unsigned long)s_tar, (unsigned)words, rc);
            }
        } else {
            for (; done < words; done++) {
                uint32_t v = 0;
                rc = swd_dp_read(addr, &v);
                if (rc != 0) {
                    break;
                }
                wl_put_u32le(rsp + 4u + done * 4u, v);
            }
        }
        wl_put_u16le(rsp + 1, (uint16_t)done);
        rsp[3] = rc == 0 ? DAP_TRANSFER_OK : xfer_status(rc);
        return rc == 0 ? 4u + words * 4u : 4u;
    }

    size_t words = count;
    if (5u + words * 4u > req_len) {
        words = (req_len - 5u) / 4u;
    }
    if (words == 0) {
        return 4;
    }

    size_t done = 0;
    int rc = 0;
    if (ap) {
        uint32_t dummy = 0;
        (void)swd_dp_read(0x04u, &dummy);
        rc = swd_mem_write(s_tar, req + 5, words * 4u);
        done = rc == 0 ? words : 0;
        if (rc == 0) {
            s_tar += (uint32_t)(words * 4u);
        } else {
            ESP_LOGW("dap", "block write 0x%08lx x %u failed rc %d",
                     (unsigned long)s_tar, (unsigned)words, rc);
        }
    } else {
        for (; done < words; done++) {
            rc = swd_dp_write(addr, wl_get_u32le(req + 5u + done * 4u));
            if (rc != 0) {
                break;
            }
        }
    }
    wl_put_u16le(rsp + 1, (uint16_t)done);
    rsp[3] = rc == 0 ? DAP_TRANSFER_OK : xfer_status(rc);
    return 4;
}

static size_t dap_transfer_abort(uint8_t *rsp)
{
    rsp[0] = DAP_ID_TRANSFER_ABORT;
    rsp[1] = 0;
    return 2;
}

static size_t dap_write_abort(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    if (req_len < 6u) {
        return 0;
    }
    int rc = swd_dp_write(DP_ADDR_ABORT, wl_get_u32le(req + 2));
    rsp[0] = DAP_ID_WRITE_ABORT;
    rsp[1] = rc == 0 ? 0 : 1;
    return 2;
}

static size_t dap_delay(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    if (req_len < 3u) {
        return 0;
    }
    esp_rom_delay_us(wl_get_u16le(req + 1));
    rsp[0] = DAP_ID_DELAY;
    rsp[1] = 0;
    return 2;
}

static size_t dap_reset_target(uint8_t *rsp)
{
    int rc = swd_reset_target(NULL);
    rsp[0] = DAP_ID_RESET_TARGET;
    rsp[1] = rc == 0 ? 0 : 1;
    rsp[2] = 0; /* default hardware reset, no custom sequence */
    return 3;
}

static size_t dap_swj_pins(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    if (req_len < 7u) {
        return 0;
    }

    uint8_t value = req[1];
    uint8_t select = req[2];
    uint32_t wait_us = wl_get_u32le(req + 3);

    if ((select & 0x80u) != 0) {
        swd_bitbang_set_reset((value & 0x80u) == 0);
    }
    if (wait_us > 1000000u) {
        wait_us = 1000000u;
    }
    if (wait_us != 0) {
        esp_rom_delay_us(wait_us);
    }

    rsp[0] = DAP_ID_SWJ_PINS;
    rsp[1] = swd_bitbang_nrst_read() ? 0x80u : 0x00u;
    return 2;
}

static size_t dap_swj_clock(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    if (req_len < 5u) {
        return 0;
    }
    swd_set_clock_hz(wl_get_u32le(req + 1));
    rsp[0] = DAP_ID_SWJ_CLOCK;
    rsp[1] = 0;
    return 2;
}

static size_t dap_swj_sequence(const uint8_t *req, size_t req_len, uint8_t *rsp)
{
    if (req_len < 2u) {
        return 0;
    }
    uint32_t bits = req[1] == 0 ? 256u : req[1];
    size_t bytes = (bits + 7u) / 8u;
    if (2u + bytes > req_len) {
        return 0;
    }
    swd_bitbang_write_bits(req + 2, bits);
    rsp[0] = DAP_ID_SWJ_SEQUENCE;
    rsp[1] = 0;
    return 2;
}

static size_t dap_swd_configure(const uint8_t *req, size_t req_len,
                                uint8_t *rsp)
{
    if (req_len < 2u) {
        return 0;
    }
    swd_bitbang_set_turnaround((req[1] & 0x01u) != 0 ? 2 : 1);
    rsp[0] = DAP_ID_SWD_CONFIGURE;
    rsp[1] = 0;
    return 2;
}

/* DAP_SWD_Sequence: [1]=sequence count, then per sequence: info byte
 * (bit0..5 = count-1, bit6 = direction) + output data. Input sequences are
 * returned in the response after the sequence count. */
static size_t dap_swd_sequence(const uint8_t *req, size_t req_len, uint8_t *rsp,
                               size_t rsp_max)
{
    if (req_len < 2u || rsp_max < 2u) {
        return 0;
    }

    uint8_t seq_count = req[1];
    size_t in = 2;
    size_t out = 2;
    uint8_t done = 0;

    rsp[0] = DAP_ID_SWD_SEQUENCE;

    for (uint8_t i = 0; i < seq_count; i++) {
        if (in >= req_len) {
            break;
        }
        uint8_t info = req[in++];
        uint32_t bits = (uint32_t)(info & 0x3Fu) + 1u;
        bool input = (info & 0x40u) != 0;
        size_t bytes = (bits + 7u) / 8u;

        if (input) {
            if (out + bytes > rsp_max) {
                break;
            }
            swd_bitbang_read_bits(rsp + out, bits);
            out += bytes;
        } else {
            if (in + bytes > req_len) {
                break;
            }
            swd_bitbang_write_bits(req + in, bits);
            in += bytes;
        }
        done++;
    }

    rsp[1] = done;
    return out;
}

size_t dap_cmd_execute(const uint8_t *req, size_t req_len, uint8_t *rsp,
                       size_t rsp_max)
{
    if (req == NULL || req_len == 0 || rsp == NULL || rsp_max < 2u) {
        return 0;
    }

    switch (req[0]) {
    case DAP_ID_INFO:
        return dap_info(req, req_len, rsp, rsp_max);
    case DAP_ID_HOST_STATUS:
        return dap_host_status(req, req_len, rsp);
    case DAP_ID_CONNECT:
        return dap_connect(req, req_len, rsp);
    case DAP_ID_DISCONNECT:
        return dap_disconnect(rsp);
    case DAP_ID_TRANSFER_CONFIGURE:
        return dap_transfer_configure(req, req_len, rsp);
    case DAP_ID_TRANSFER:
        return dap_transfer(req, req_len, rsp, rsp_max);
    case DAP_ID_TRANSFER_BLOCK:
        return dap_transfer_block(req, req_len, rsp, rsp_max);
    case DAP_ID_TRANSFER_ABORT:
        return dap_transfer_abort(rsp);
    case DAP_ID_WRITE_ABORT:
        return dap_write_abort(req, req_len, rsp);
    case DAP_ID_DELAY:
        return dap_delay(req, req_len, rsp);
    case DAP_ID_RESET_TARGET:
        return dap_reset_target(rsp);
    case DAP_ID_SWJ_PINS:
        return dap_swj_pins(req, req_len, rsp);
    case DAP_ID_SWJ_CLOCK:
        return dap_swj_clock(req, req_len, rsp);
    case DAP_ID_SWJ_SEQUENCE:
        return dap_swj_sequence(req, req_len, rsp);
    case DAP_ID_SWD_CONFIGURE:
        return dap_swd_configure(req, req_len, rsp);
    case DAP_ID_SWD_SEQUENCE:
        return dap_swd_sequence(req, req_len, rsp, rsp_max);
    default:
        rsp[0] = DAP_ID_UNSUPPORTED;
        return 1;
    }
}
