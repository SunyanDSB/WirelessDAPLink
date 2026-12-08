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

/* 32-bit, single auto-increment, device enabled, debug master type (bit 29):
 * PPB reads (0xE0000000 range) stall without MasterType. */
#define CSW_32BIT_INC 0x23000052u

#define CTRL_STICKYORUN (1u << 1)
#define CTRL_WDATAERR (1u << 3)
#define CTRL_STICKYERR (1u << 5)
#define CTRL_ERROR_MASK (CTRL_STICKYORUN | CTRL_WDATAERR | CTRL_STICKYERR)
#define ABORT_CLEAR 0x1Eu

#define WAIT_DELAY_US 2u

/* Words per block transfer in mem_read_once(). One block holds the timing
 * critical section once; 32 words is ~0.4 ms at 3.9 MHz and ~1.5 ms at
 * 1 MHz, short enough not to starve the other core-1 work. */
#define READ_CHUNK_WORDS 32u
#define WRITE_CHUNK_WORDS 32u

/* Internal return codes; callers only care about 0 vs non-zero. */
#define ERR_WAIT (-1)
#define ERR_PROTOCOL (-2)
#define ERR_FAULT (-3)
#define ERR_STICKY (-4)

static bool s_ready;
static bool s_connected;
static uint32_t s_retries = 50u;
static uint32_t s_wait_count;
static uint32_t s_fault_count;
static uint32_t s_word_gap_us = 5u;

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
            s_wait_count++;
            esp_rom_delay_us(WAIT_DELAY_US);
            continue;
        }
        if (ack == SWD_ACK_FAULT) {
            s_fault_count++;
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
    s_connected = false;

    int seq = swd_bitbang_sequence();
    swd_line_reset();
    swd_jtag_to_swd();
    if (seq != 1) {
        swd_line_reset();
    }
    if (seq == 2) {
        swd_idle_clocks_high(4);
    } else {
        swd_idle_clocks(4);
    }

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

    for (int attempt = 0; attempt < 6; attempt++) {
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
            /* Then release and probe before a firmware that repurposes the
             * debug pins (or sleeps) can take over. Run the probe at the
             * highest clock and drop the extra line reset so the first
             * request reaches the DP as early as possible after release;
             * firmware that disables SWD in its first microseconds is only
             * catchable inside this window. */
            uint32_t saved_hz = swd_bitbang_clock();
            swd_bitbang_set_clock(2000000u);
            swd_bitbang_set_reset(false);
            for (int i = 0; i < 400 && rc != 0; i++) {
                id = 0;
                swd_line_reset();
                swd_jtag_to_swd();
                swd_idle_clocks(4);
                rc = transfer(false, true, DP_IDCODE, &id);
            }
            swd_bitbang_set_clock(saved_hz);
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

static int select_ap0(void)
{    uint32_t d = 0;
    int rc = 0;

    if (!s_connected) {
        rc = swd_connect(NULL);
        if (rc != 0) {
            return rc;
        }
    }

    /* Clear any posted result left by a previous session before writing. */
    (void)swd_ap_read(AP_CSW, &d);

    /* Power up the debug domain and select AP0. AP writes are posted; give
     * the AP time between them and follow each with an AP read. */
    rc = swd_dp_write(DP_ABORT, ABORT_CLEAR);
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_ap_read(AP_CSW, &d);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_dp_write(DP_CTRL_STAT, DP_CTRL_PWRUP);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_ap_read(AP_CSW, &d);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_dp_read(DP_CTRL_STAT, &d);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_dp_write(DP_SELECT, 0x00000000u);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_ap_read(AP_CSW, &d);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_ap_write(AP_CSW, CSW_32BIT_INC);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_dp_read(DP_CTRL_STAT, &d);
    }
    esp_rom_delay_us(200);
    if (rc == 0) {
        rc = swd_ap_read(AP_CSW, &d);
    }
    esp_rom_delay_us(200);
    return rc;
}

int swd_ap_init(void)
{
    engine_init();
    return select_ap0();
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

/* Select AP0 and point TAR at addr, leaving the posted-read pipeline ready
 * so the next DRW read returns the word at addr. */
static int ap_point_to(uint32_t addr)
{
    uint32_t d = 0;
    int rc = select_ap0();
    if (rc == 0) {
        /* Complete the posted CSW write. */
        rc = swd_ap_read(AP_CSW, &d);
    }
    if (rc == 0) {
        rc = swd_ap_write(AP_TAR, addr);
    }
    if (rc == 0) {
        /* Complete the posted TAR write; AP reads are posted, so each of
         * these returns the previous result. */
        (void)swd_dp_read(0x00, &d);
        (void)swd_dp_read(0x04, &d);
        rc = swd_ap_read(AP_CSW, &d);
    }
    if (rc == 0) {
        rc = swd_ap_read(AP_TAR, &d);
    }
    if (rc == 0) {
        rc = swd_ap_read(AP_DRW, &d); /* posted: returns the TAR value */
    }
    return rc;
}

static int mem_read_once(uint32_t addr, void *buf, size_t len)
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

    int rc = ap_point_to(addr);
    if (rc != 0) {
        return rc;
    }

    /* AP reads are posted: ap_point_to() already returned the TAR value, so
     * each read below returns the previous address's data. A failed transfer
     * locks the DP until a line reset, so fail out and let the caller retry
     * the whole transfer from a fresh connection. Block transfers hold the
     * critical section once per chunk instead of once per word. */
    const uint8_t req = req_byte(true, true, AP_DRW);
    size_t i = 0;
    while (i < words) {
        size_t n = words - i;
        if (n > READ_CHUNK_WORDS) {
            n = READ_CHUNK_WORDS;
        }
        size_t done = 0;
        int ack = swd_xfer_read_block(req, &out[i], n, &done);
        if (ack != SWD_ACK_OK) {
            ESP_LOGW(TAG, "read failed at word %u (ack %d)",
                     (unsigned)(i + done), ack);
            return ack == SWD_ACK_WAIT ? ERR_WAIT
                   : ack == SWD_ACK_FAULT ? ERR_FAULT
                                          : ERR_PROTOCOL;
        }
        i += n;
        if (s_word_gap_us != 0) {
            esp_rom_delay_us(s_word_gap_us);
        }
    }
    rc = check_errors();
    return rc;
}

static int mem_write_once(uint32_t addr, const void *buf, size_t len)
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
    uint32_t d = 0;
    if (rc == 0) {
        rc = swd_ap_read(AP_CSW, &d); /* complete the CSW write */
    }
    if (rc == 0) {
        rc = swd_ap_write(AP_TAR, addr);
    }
    if (rc == 0) {
        (void)swd_dp_read(0x00, &d);
        (void)swd_dp_read(0x04, &d);
        rc = swd_ap_read(AP_CSW, &d);
    }
    if (rc == 0) {
        rc = swd_ap_read(AP_TAR, &d);
    }
    /* AP writes are posted; a block transfer issues them back-to-back with
     * the critical section taken once per chunk instead of once per word. */
    const uint8_t req = req_byte(true, false, AP_DRW);
    size_t i = 0;
    while (rc == 0 && i < words) {
        size_t n = words - i;
        if (n > WRITE_CHUNK_WORDS) {
            n = WRITE_CHUNK_WORDS;
        }
        size_t done = 0;
        int ack = swd_xfer_write_block(req, &in[i], n, &done);
        if (ack != SWD_ACK_OK) {
            ESP_LOGW(TAG, "write failed at word %u (ack %d)",
                     (unsigned)(i + done), ack);
            rc = ack == SWD_ACK_WAIT ? ERR_WAIT
                 : ack == SWD_ACK_FAULT ? ERR_FAULT
                                        : ERR_PROTOCOL;
            break;
        }
        i += n;
        if (s_word_gap_us != 0) {
            esp_rom_delay_us(s_word_gap_us);
        }
    }
    if (rc == 0) {
        /* Give the AP time to finish the posted DRW write; a few idle
         * clocks let the target return to the idle state. */
        swd_idle_clocks(8);
        for (int i = 0; i < 5; i++) {
            esp_rom_delay_us(1000);
            rc = swd_dp_read(DP_RDBUFF, &d);
            if (rc == 0) {
                break;
            }
        }
        if (rc != 0) {
            ESP_LOGW(TAG, "write drain failed (ack %lu)",
                     (unsigned long)swd_last_ack());
        }
    }
    if (rc == 0) {
        rc = check_errors();
    }
    return rc;
}

/* A protocol error can leave the DP unresponsive until a line reset, so a
 * failed AP transaction is retried after a fresh connection. */
int swd_mem_read(uint32_t addr, void *buf, size_t len)
{
    if (buf == NULL || (addr & 3u) != 0 || (len & 3u) != 0) {
        return -1;
    }
    int rc = -1;
    for (int attempt = 0; attempt < 6; attempt++) {
        rc = mem_read_once(addr, buf, len);
        if (rc == 0) {
            return 0;
        }
        ESP_LOGW(TAG, "read retry %d rc %d at 0x%08lx len %u", attempt, rc,
                 (unsigned long)addr, (unsigned)len);
        if (attempt < 5) {
            (void)swd_connect(NULL);
        }
    }
    return rc;
}

int swd_mem_write(uint32_t addr, const void *buf, size_t len)
{
    if (buf == NULL || (addr & 3u) != 0 || (len & 3u) != 0) {
        return -1;
    }
    int rc = -1;
    for (int attempt = 0; attempt < 6; attempt++) {
        rc = mem_write_once(addr, buf, len);
        if (rc == 0) {
            return 0;
        }
        if (attempt < 5) {
            (void)swd_connect(NULL);
        }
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

void swd_reset_ack_stats(void)
{
    s_wait_count = 0;
    s_fault_count = 0;
}

uint32_t swd_wait_count(void)
{
    return s_wait_count;
}

uint32_t swd_fault_count(void)
{
    return s_fault_count;
}

void swd_set_word_gap_us(uint32_t us)
{
    if (us > 10000u) {
        us = 10000u;
    }
    s_word_gap_us = us;
}

uint32_t swd_get_word_gap_us(void)
{
    return s_word_gap_us;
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
