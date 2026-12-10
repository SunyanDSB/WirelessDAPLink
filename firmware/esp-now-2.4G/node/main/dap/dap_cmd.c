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
static const char *TAG = "dap";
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

/* Highest SWD clock the bitbang engine is validated at through the DAP path;
 * higher host requests are clamped instead of failing mid-transfer. */
#define DAP_MAX_CLOCK_HZ 6000000u

/* DP register addresses. */
#define DP_ADDR_ABORT 0x00u
#define DP_ADDR_RDBUFF 0x0Cu

static uint32_t s_match_retries;
static uint32_t s_wait_retries = 100u;
/* Match mask set by a write carrying the MATCH_MASK bit; 0xFFFFFFFF means
 * an exact compare. */
static uint32_t s_match_mask = 0xFFFFFFFFu;

/* Session default when the host does not send SWJ_Clock; a host value always
 * wins. 6 MHz is verified over the wireless path (1 MB flash runs + readback). */
#define DAP_DEFAULT_CLOCK_HZ 6000000u
static bool s_clock_set;
static uint32_t s_tar;
static uint8_t s_apbanksel; /* SELECT.APBANKSEL, needed to decode AP offsets */
static bool s_tar_valid;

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
    s_match_retries = 0;
    s_clock_set = false;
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
        /* SWD plus Atomic Commands, like DAPLink advertises. Hosts size their
         * command batching from this bit. */
        rsp[2] = (uint8_t)(DAP_CAP_SWD | 0x10u);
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
    if (!s_clock_set) {
        swd_set_clock_hz(DAP_DEFAULT_CLOCK_HZ);
    }
    s_match_mask = 0xFFFFFFFFu;
    s_apbanksel = 0;
    if (swd_connect(NULL) == 0) {
        /* Port selection only, like the CMSIS-DAP reference: the host powers
         * up the debug domain and sets CSW/TAR itself. */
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
    s_wait_retries = wait_retries;
    rsp[0] = DAP_ID_TRANSFER_CONFIGURE;
    rsp[1] = 0;
    return 2;
}

/* Map the SWD engine result (SWD_ACK_OK/WAIT/FAULT, SWD_XFER_ERROR) to the
 * CMSIS-DAP transfer status byte. */
static uint8_t xfer_status(int rc)
{
    switch (rc) {
    case SWD_ACK_OK:
        return DAP_TRANSFER_OK;
    case SWD_ACK_WAIT:
        return DAP_TRANSFER_WAIT;
    case SWD_ACK_FAULT:
        return DAP_TRANSFER_FAULT;
    default:
        return DAP_TRANSFER_ERROR;
    }
}

/* --- Raw SWD transfers (CMSIS-DAP reference semantics) -----------------
 * Requests are executed directly on the wire with the host's own CSW/TAR
 * (no engine-side reconfiguration). AP accesses are posted, so every AP
 * read starts by discarding the pending value with a DP RDBUFF read. */

static uint8_t swd_req_from_dap(uint8_t dap_r)
{
    uint8_t q = (uint8_t)(0x81u | ((dap_r & 0x0Fu) << 1));

    if (__builtin_popcount(q & 0x1Eu) & 1) {
        q |= 0x20u;
    }
    return q;
}

static int raw_xfer(uint8_t dap_r, uint32_t *data, bool write)
{
    uint8_t req = swd_req_from_dap(dap_r);

    for (uint32_t t = 0; t <= s_wait_retries; t++) {
        int rc = swd_xfer(req, data, write);
        if (rc != SWD_ACK_WAIT) {
            return rc;
        }
        esp_rom_delay_us(50);
    }
    return SWD_ACK_WAIT;
}

/* Absorb whatever state the last AP access left behind. A DP CTRL/STAT read
 * does this reliably on this target; the posted value (if any) is dropped by
 * the following AP read. */
static void rd_buff_discard(void)
{
    uint32_t d = 0;

    /* DP CTRL/STAT read first: absorbs a rejected first AP access; RDBUFF
     * then takes any pending posted value without triggering a new read. */
    (void)raw_xfer(0x06u, &d, false);
    (void)raw_xfer(0x0Eu, &d, false);
}

/* Writes are followed by a DP read; an RDBUFF drain right before or after a
 * write makes this target answer WAIT. */
static void dp_absorb(void)
{
    uint32_t d = 0;

    (void)raw_xfer(0x06u, &d, false);
}




/* DAP_Transfer: [0]=cmd [1]=index [2]=count, then per request:
 * request byte | value (write) | match value (match) | mask (match mask).
 * Response (CMSIS-DAP v2): [0]=cmd [1]=count [2]=transfer response, then the
 * read data (4 B each) or the match result byte; there is no request echo. */
static void rd_buff_flush(void)
{
    uint32_t d = 0;

    (void)raw_xfer(0x0Eu, &d, false);
}

/* Register write for a target that rejects the first AP access after an AP
 * write: DP ABORT first, then absorb around the write. */
static int ap_reg_write(uint8_t dap_r, uint32_t val)
{
    int rc;

    dp_absorb();
    rc = raw_xfer(dap_r, &val, true);
    if (rc == 0) {
        dp_absorb();
    }
    return rc;
}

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
    bool post_read = false;

    rsp[0] = DAP_ID_TRANSFER;

    for (uint8_t i = 0; i < want; i++) {
        if (in >= req_len) {
            break;
        }
        uint8_t r = req[in++];
        bool ap = (r & 0x01u) != 0;
        bool rnw = (r & 0x02u) != 0;
        bool match = rnw && (r & 0x10u) != 0;
        /* A write with the MATCH_MASK bit supplies the mask used by later
         * match reads; it does not touch the target (CMSIS-DAP reference
         * semantics, DAP.c "Write match mask"). */
        bool mask_write = !rnw && (r & 0x20u) != 0;
        uint32_t value = 0;

        if (!rnw || match) {
            if (in + 4u > req_len) {
                break;
            }
            value = wl_get_u32le(req + in);
            in += 4;
        }

        if (mask_write) {
            s_match_mask = value;
            done++;
            continue;
        }

        /* Only a normal read returns data. A match read carries no data in
         * the response (CMSIS-DAP: "no data is sent for other operations"). */
        size_t need = (rnw && !match) ? 4u : 0u;
        if (out + need > rsp_max) {
            break;
        }

        uint32_t rd = 0;
        int rc;

        if (rnw && !match) {
            if (!ap) {
                if (post_read) {
                    rd_buff_flush();
                    post_read = false;
                }
                rc = raw_xfer(r, &rd, false);
            } else {
                /* AP reads are posted: the first access only starts the read,
                 * every later one returns the previous value. The last read
                 * of a run is fetched with RDBUFF instead of starting yet
                 * another read, so TAR advances exactly once per requested
                 * word and the next packet continues at the right address. */
                /* Banked data registers (BD0..BD3, APBANKSEL = 1) chain one
                 * access behind like DRW but are read here without the RDBUFF
                 * handshake: issue the read twice and keep the second value,
                 * otherwise the previous register's data is returned. */
                if (s_apbanksel == 1u) {
                    uint32_t skip = 0;

                    rc = raw_xfer(r, &skip, false);
                    if (rc == 0) {
                        rc = raw_xfer(r, &rd, false);
                    }
                    if (rc != 0) {
                        status = xfer_status(rc);
                        break;
                    }
                    wl_put_u32le(rsp + out, rd);
                    out += 4;
                    done++;
                    continue;
                }

                bool next_ap_read = false;

                if (i + 1u < want && in < req_len) {
                    uint8_t nr = req[in];

                    next_ap_read = (nr & 0x01u) != 0 && (nr & 0x02u) != 0 &&
                                   (nr & 0x10u) == 0;
                }
                if (!post_read) {
                    uint32_t d = 0;

                    /* Drop any value the AP still holds from an earlier run
                     * (another host, another transfer) before starting this
                     * one; otherwise RDBUFF would hand back stale data. */
                    (void)raw_xfer(0x0Eu, &d, false);
                    rc = raw_xfer(r, &d, false); /* post */
                    if (rc != 0) {
                        status = xfer_status(rc);
                        break;
                    }
                    post_read = true;
                }
                if (next_ap_read) {
                    rc = raw_xfer(r, &rd, false);
                } else {
                    rc = raw_xfer(0x0Eu, &rd, false); /* RDBUFF: last of run */
                    post_read = false;
                }
            }
            if (rc != 0) {
                status = xfer_status(rc);
                break;
            }
            wl_put_u32le(rsp + out, rd);
            out += 4;
            done++;
            continue;
        }

        if (match) {
            bool hit = false;

            if (post_read) {
                rd_buff_flush();
                post_read = false;
            }
            rc = 0;
            if (ap) {
                uint32_t d = 0;

                /* Post one read before polling. Every later AP read returns
                 * the value the previous access fetched and posts the next, so
                 * TAR advances exactly once per poll (CMSIS-DAP reference
                 * semantics). Posting inside the loop made TAR run ahead and
                 * match polling could never settle. */
                rc = raw_xfer(r, &d, false);
                if (rc == 0) {
                    post_read = true;
                }
            }
            for (uint32_t t = 0; rc == 0 && t <= s_match_retries; t++) {
                rc = raw_xfer(r, &rd, false);
                if (rc != 0) {
                    break;
                }
                hit = (rd & s_match_mask) == (value & s_match_mask);
                if (hit) {
                    break;
                }
            }
            if (rc != 0) {
                status = xfer_status(rc);
                break;
            }
            if (!hit) {
                /* A failed match neither returns a data byte nor counts as
                 * an executed transfer: the CMSIS-DAP reference breaks out
                 * before incrementing its response counter and only raises
                 * DAP_TRANSFER_MISMATCH. */
                status = (uint8_t)(DAP_TRANSFER_OK | DAP_TRANSFER_MISMATCH);
                break;
            }
            done++; /* a successful match returns no data either */
            continue;
        }

        /* Write */
        if (post_read) {
            rd_buff_flush();
            post_read = false;
        }
        rc = ap ? ap_reg_write(r, value) : raw_xfer(r, &value, true);
        if (rc == 0 && !ap && (r & 0x0Cu) == 0x08u) {
            s_apbanksel = (uint8_t)((value >> 4) & 0x0Fu);
        }
        if (rc != 0) {
            status = xfer_status(rc);
            break;
        }
        if (ap && (r & 0x0Cu) == 0x04u && s_apbanksel == 0u) {
            s_tar = value;
            s_tar_valid = true;
        }
        done++;
    }

    if (post_read) {
        rd_buff_flush();
    }

    if (status != DAP_TRANSFER_OK) {
        ESP_LOGW(TAG, "transfer fail %u/%u status %02x", (unsigned)done,
                 (unsigned)want, (unsigned)status);
    }

    rsp[1] = done;
    rsp[2] = status;
    return out;
}

/* DAP_TransferBlock: [1]=index [2..3]=count LE [4]=request.
 * Response (CMSIS-DAP v2): [0]=cmd [1..2]=count LE [3]=response, then data.
 * AP blocks are posted: the first read is primed, the pending value drained
 * with RDBUFF at the end; the host's TAR/CSW are used unchanged. */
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

    rsp[0] = DAP_ID_TRANSFER_BLOCK;
    rsp[1] = 0;
    rsp[2] = 0;
    rsp[3] = DAP_TRANSFER_ERROR;

    if ((r & 0x30u) != 0) {
        return 4; /* match transfers are not supported in blocks */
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
            uint32_t d = 0;

            rd_buff_discard();
            rc = raw_xfer(r, &d, false); /* prime the first read */
        }
        for (; rc == 0 && done < words; done++) {
            uint32_t v = 0;
            uint8_t req = r;

            if (ap && done + 1u == words) {
                /* Fetch the last word with RDBUFF instead of starting another
                 * posted read: TAR then advances exactly `words` and the
                 * pipeline is left empty for the next block packet. */
                req = 0x0Eu;
            }
            rc = raw_xfer(req, &v, false);
            if (rc != 0) {
                break;
            }
            wl_put_u32le(rsp + 4u + done * 4u, v);
        }
        if (rc == 0 && ap && s_tar_valid) {
            s_tar += (uint32_t)(words * 4u);
        }

        wl_put_u16le(rsp + 1, (uint16_t)done);
        rsp[3] = rc == 0 ? DAP_TRANSFER_OK : xfer_status(rc);
        if (rc != 0) {
            ESP_LOGW(TAG, "block read fail r=%02x cnt=%u done=%u rc=%d",
                     (unsigned)r, (unsigned)count, (unsigned)done, rc);
        }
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
        dp_absorb();
    }
    for (; done < words; done++) {
        uint32_t v = wl_get_u32le(req + 5u + done * 4u);

        rc = raw_xfer(r, &v, true);
        if (rc != 0) {
            break;
        }
    }
    if (rc == 0 && ap) {
        dp_absorb();
        if (s_tar_valid) {
            s_tar += (uint32_t)(words * 4u);
        }
    }

    wl_put_u16le(rsp + 1, (uint16_t)done);
    rsp[3] = rc == 0 ? DAP_TRANSFER_OK : xfer_status(rc);
    if (rc != 0) {
        ESP_LOGW(TAG, "block write fail r=%02x cnt=%u done=%u rc=%d",
                 (unsigned)r, (unsigned)count, (unsigned)done, rc);
    }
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
    uint32_t clock_hz = wl_get_u32le(req + 1);
    /* The bitbang engine is validated at 6 MHz through the DAP path (about
     * 7.5 MHz standalone). Hosts such as Keil request 10 MHz by default; run
     * at the validated rate instead of failing. */
    if (clock_hz > DAP_MAX_CLOCK_HZ) {
        ESP_LOGW(TAG, "host clock %lu Hz clamped to %lu Hz",
                 (unsigned long)clock_hz, (unsigned long)DAP_MAX_CLOCK_HZ);
        clock_hz = DAP_MAX_CLOCK_HZ;
    }
    swd_set_clock_hz(clock_hz);
    ESP_LOGI(TAG, "host clock %lu Hz", (unsigned long)clock_hz);
    s_clock_set = true;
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
    case 0x7Fu: { /* DAP_ExecuteCommands: run sub-commands atomically. */
        if (req_len < 2u) {
            return 0;
        }
        uint8_t count = req[1];
        size_t in = 2;
        size_t out = 2;
        uint8_t done = 0;

        rsp[0] = 0x7Fu;
        rsp[1] = 0;
        while (done < count && in + 2u <= req_len) {
            uint8_t cmd = req[in];
            uint8_t len = req[in + 1u];
            if (in + 2u + len > req_len || out + 2u > rsp_max) {
                break;
            }
            size_t n = dap_cmd_execute(req + in + 2u, len, rsp + out + 2u,
                                       rsp_max - out - 2u);
            if (n == 0) {
                break;
            }
            rsp[out] = cmd;
            rsp[out + 1u] = (uint8_t)n;
            out += 2u + n;
            in += 2u + len;
            done++;
        }
        rsp[1] = done;
        return out;
    }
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
