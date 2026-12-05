#include "swd/swd_dp_ap.h"

#include <stdbool.h>

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "swd/swd_bitbang.h"

#define TAG "swd"

/* DP registers (A[3:2] selects the address; SELECT chooses the bank). */
#define DP_IDCODE 0x00u
#define DP_ABORT 0x00u
#define DP_CTRL_STAT 0x04u
#define DP_SELECT 0x08u
#define DP_RDBUFF 0x0Cu

/* AP registers, bank 0. */
#define AP_CSW 0x00u
#define AP_TAR 0x04u
#define AP_DRW 0x0Cu

/* 32-bit, single auto-increment, device enabled. */
#define CSW_32BIT_INC 0x23000052u

#define CTRL_STICKYORUN (1u << 1)
#define CTRL_WDATAERR (1u << 3)
#define CTRL_STICKYERR (1u << 5)
#define CTRL_ERROR_MASK (CTRL_STICKYORUN | CTRL_WDATAERR | CTRL_STICKYERR)
#define ABORT_CLEAR 0x1Eu

#define WAIT_DELAY_US 2u

/* Internal return codes; callers only care about 0 vs non-zero. */
#define ERR_WAIT (-1)
#define ERR_PROTOCOL (-2)
#define ERR_FAULT (-3)
#define ERR_STICKY (-4)

static bool s_ready;
static bool s_connected;
static bool s_powered;
static uint32_t s_retries = 50u;

static void engine_init(void)
{
    if (s_ready) {
        return;
    }
    /* Dedicated GPIO channels belong to the core that allocates them, so the
     * engine must be used from a task pinned to core1 (the console worker in
     * P3.5, dap_task in P5). */
    swd_bitbang_init();
    s_ready = true;
}

static uint8_t req_byte(bool ap, bool rnw, uint8_t addr)
{
    uint8_t req = 0x81u; /* start bit + park bit */
    if (ap) {
        req |= 0x02u;
    }
    if (rnw) {
        req |= 0x04u;
    }
    req |= (uint8_t)((addr & 0x0Cu) << 1); /* A2/A3 -> request bits 3/4 */
    if (__builtin_popcount(req & 0x1Eu) & 1) {
        req |= 0x20u; /* parity over APnDP, RnW, A[3:2] */
    }
    return req;
}

static int transfer(bool ap, bool rnw, uint8_t addr, uint32_t *data)
{
    uint8_t req = req_byte(ap, rnw, addr);

    for (uint32_t attempt = 0; attempt <= s_retries; attempt++) {
        int ack = swd_xfer(req, data, !rnw);
        if (ack == SWD_ACK_OK) {
            return 0;
        }
        if (ack == SWD_ACK_WAIT) {
            esp_rom_delay_us(WAIT_DELAY_US);
            continue;
        }
        if (ack == SWD_ACK_FAULT) {
            return ERR_FAULT;
        }
        return ERR_PROTOCOL;
    }
    return ERR_WAIT;
}

int swd_dp_read(uint8_t addr, uint32_t *val)
{
    engine_init();
    return transfer(false, true, addr, val);
}

int swd_dp_write(uint8_t addr, uint32_t val)
{
    engine_init();
    return transfer(false, false, addr, &val);
}

int swd_ap_read(uint8_t addr, uint32_t *val)
{
    engine_init();
    return transfer(true, true, addr, val);
}

int swd_ap_write(uint8_t addr, uint32_t val)
{
    engine_init();
    return transfer(true, false, addr, &val);
}

int swd_connect(uint32_t *idcode)
{
    engine_init();
    s_powered = false;
    s_connected = false;

    swd_line_reset();
    swd_jtag_to_swd();
    swd_line_reset();
    swd_idle_clocks(4);

    uint32_t id = 0;
    int rc = transfer(false, true, DP_IDCODE, &id);
    if (rc != 0 || id == 0 || id == 0xFFFFFFFFu) {
        /* One retry after a fresh line reset; a cold target can miss the
         * first request while its debug port is still powering up. */
        swd_line_reset();
        swd_idle_clocks(4);
        id = 0;
        rc = transfer(false, true, DP_IDCODE, &id);
    }

    if (rc != 0) {
        ESP_LOGW(TAG, "no IDCODE (rc %d)", rc);
        return rc;
    }
    ESP_LOGI(TAG, "IDCODE 0x%08lx", (unsigned long)id);
    s_connected = true;
    if (idcode != NULL) {
        *idcode = id;
    }
    return 0;
}

int swd_connect_under_reset(uint32_t *idcode)
{
    engine_init();

    for (int attempt = 0; attempt < 3; attempt++) {
        uint32_t id = 0;

        /* First try with nRESET still asserted: the debug port of some parts
         * answers in this window even when the core is held in reset. */
        swd_bitbang_set_reset(true);
        esp_rom_delay_us(20000);
        swd_line_reset();
        swd_jtag_to_swd();
        swd_line_reset();
        swd_idle_clocks(4);
        int rc = transfer(false, true, DP_IDCODE, &id);

        if (rc != 0) {
            /* Then release and probe immediately, before a firmware that
             * repurposes the debug pins (or sleeps) can take over. */
            swd_bitbang_set_reset(false);
            swd_line_reset();
            swd_jtag_to_swd();
            swd_line_reset();
            swd_idle_clocks(4);
            rc = transfer(false, true, DP_IDCODE, &id);
        } else {
            swd_bitbang_set_reset(false);
        }

        if (rc == 0 && id != 0 && id != 0xFFFFFFFFu) {
            ESP_LOGI(TAG, "IDCODE 0x%08lx (under reset)",
                     (unsigned long)id);
            if (idcode != NULL) {
                *idcode = id;
            }
            return 0;
        }
    }

    ESP_LOGW(TAG, "no IDCODE under reset");
    return -1;
}

#define DP_CTRL_PWRUP 0x50000000u
#define DP_CTRL_PWRUP_ACK 0xA0000000u

/* The debug power domain must be up before any AP access. */
static int dp_power_up(void)
{
    if (s_powered) {
        return 0;
    }
    (void)swd_dp_write(DP_ABORT, ABORT_CLEAR);

    int rc = swd_dp_write(DP_CTRL_STAT, DP_CTRL_PWRUP);
    if (rc != 0) {
        return rc;
    }

    uint32_t ctrl = 0;
    for (int i = 0; i < 50; i++) {
        rc = swd_dp_read(DP_CTRL_STAT, &ctrl);
        if (rc == 0 && (ctrl & DP_CTRL_PWRUP_ACK) != 0) {
            break;
        }
        esp_rom_delay_us(200);
    }
    ESP_LOGI(TAG, "ctrl/stat 0x%08lx", (unsigned long)ctrl);
    s_powered = true;
    return 0;
}

static int select_ap0(void)
{
    int rc = 0;
    if (!s_connected) {
        rc = swd_connect(NULL);
        if (rc != 0) {
            return rc;
        }
    }
    rc = dp_power_up();
    if (rc == 0) {
        rc = swd_dp_write(DP_SELECT, 0x00000000u);
    }
    if (rc == 0) {
        rc = swd_ap_write(AP_CSW, CSW_32BIT_INC);
    }
    return rc;
}

static int check_errors(void)
{
    uint32_t ctrl = 0;
    int rc = swd_dp_read(DP_CTRL_STAT, &ctrl);
    if (rc != 0) {
        return rc;
    }
    if ((ctrl & CTRL_ERROR_MASK) != 0) {
        ESP_LOGW(TAG, "ctrl/stat 0x%08lx", (unsigned long)ctrl);
        (void)swd_dp_write(DP_ABORT, ABORT_CLEAR);
        return ERR_STICKY;
    }
    return 0;
}

int swd_mem_read(uint32_t addr, void *buf, size_t len)
{
    if (buf == NULL || (addr & 3u) != 0 || (len & 3u) != 0) {
        return -1;
    }
    engine_init();
    if (len == 0) {
        return 0;
    }

    uint32_t *out = (uint32_t *)buf;
    size_t words = len / 4u;

    int rc = select_ap0();
    if (rc == 0) {
        rc = swd_ap_write(AP_TAR, addr);
    }
    if (rc != 0) {
        return rc;
    }

    /* AP reads are posted: the value read from DRW belongs to the previous
     * transfer, and the last result is collected through RDBUFF. */
    uint32_t v = 0;
    rc = swd_ap_read(AP_DRW, &v);
    for (size_t i = 0; rc == 0 && i + 1 < words; i++) {
        rc = swd_ap_read(AP_DRW, &v);
        out[i] = v;
    }
    if (rc == 0) {
        rc = swd_dp_read(DP_RDBUFF, &v);
    }
    if (rc == 0) {
        out[words - 1] = v;
    }
    if (rc == 0) {
        rc = check_errors();
    }
    return rc;
}

int swd_mem_write(uint32_t addr, const void *buf, size_t len)
{
    if (buf == NULL || (addr & 3u) != 0 || (len & 3u) != 0) {
        return -1;
    }
    engine_init();
    if (len == 0) {
        return 0;
    }

    const uint32_t *in = (const uint32_t *)buf;
    size_t words = len / 4u;

    int rc = select_ap0();
    if (rc == 0) {
        rc = swd_ap_write(AP_TAR, addr);
    }
    for (size_t i = 0; rc == 0 && i < words; i++) {
        rc = swd_ap_write(AP_DRW, in[i]);
    }
    if (rc == 0) {
        uint32_t v = 0;
        rc = swd_dp_read(DP_RDBUFF, &v); /* drain the posted write */
    }
    if (rc == 0) {
        rc = check_errors();
    }
    return rc;
}

int swd_reset_target(uint32_t *idcode)
{
    engine_init();
    swd_target_reset();
    return swd_connect(idcode);
}

void swd_set_retries(uint32_t retries)
{
    s_retries = retries;
}

uint32_t swd_get_retries(void)
{
    return s_retries;
}

void swd_set_clock_hz(uint32_t hz)
{
    engine_init();
    swd_bitbang_set_clock(hz);
}

uint32_t swd_get_clock_hz(void)
{
    return swd_bitbang_clock();
}
