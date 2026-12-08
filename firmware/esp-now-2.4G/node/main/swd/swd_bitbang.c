#include "swd/swd_bitbang.h"

#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_clk_tree.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/dedic_gpio_cpu_ll.h"
#include "hal/dedic_gpio_ll.h"
#include "hal/gpio_ll.h"
#include "esp_private/periph_ctrl.h"
#include "sdkconfig.h"
#include "soc/clk_tree_defs.h"
#include "soc/dedic_gpio_periph.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
#include "soc/gpio_struct.h"
#include "soc/soc.h"

#define TAG "swd"

#define SWDIO_GPIO CONFIG_WL_SWD_SWDIO_GPIO
#define SWCLK_GPIO CONFIG_WL_SWD_SWCLK_GPIO
#define NRESET_GPIO CONFIG_WL_SWD_NRESET_GPIO

#if SWDIO_GPIO == SWCLK_GPIO || SWDIO_GPIO == NRESET_GPIO || \
    SWCLK_GPIO == NRESET_GPIO
#error "SWD pins must be distinct"
#endif

#if SWDIO_GPIO > 19 || SWCLK_GPIO > 19 || NRESET_GPIO > 19
#warning "SWD pins above GPIO19 may conflict with USB on ESP32-S3"
#endif

/* All three pins are driven through the GPIO registers directly. s_nrst is
 * the reset line level (1 = released) so that clocking never disturbs it. */
static uint32_t s_nrst = 1u;
static bool s_nrst_float;
static bool s_inited;
static bool s_pins_ok;
static bool s_dedic_clk_on;
static uint32_t s_half_cycles;
static uint32_t s_half_iters;
static uint32_t s_clock_hz;
static uint32_t s_cpu_hz;
static uint32_t s_last_ack;
static int s_switch_order;
static portMUX_TYPE s_xfer_mux = portMUX_INITIALIZER_UNLOCKED;

/* CMSIS-DAP swd_conf.turnaround (default 1). */
static int s_turnaround = 1;

/* Bring-up knobs; see swd_bitbang.h. The drive default is 5 mA: on long
 * jumper wires the SDK default (20 mA) rings badly enough that back-to-back
 * AP reads desync the target above ~60 kHz, while 5 mA is clean past 1 MHz. */
static int s_sample_phase;
static int s_drive_cap;
static int s_idle_clocks;

/* Clock the 33-bit dummy data phase on a FAULT response (CMSIS-DAP
 * swd_conf.data_phase). The F103C8T6 locks its DP into a protocol-error
 * state if those clocks are sent, so they are off by default. WAIT always
 * clocks the dummy phase, as required. */
static int s_fault_phase;

void swd_bitbang_set_fault_phase(int on)
{
    s_fault_phase = on ? 1 : 0;
}

int swd_bitbang_fault_phase(void)
{
    return s_fault_phase;
}

/* Connection sequence variant (see swd_bitbang.h):
 *   0 = reset, switch, reset, idle low   (historical workaround)
 *   1 = reset, switch, idle low          (no second line reset)
 *   2 = reset, switch, idle high
 *   3 = reset without trailing idle, switch, reset, idle low  (default)
 *
 * Variant 3 is what the F103C8T6 answers: the four low idle clocks \after the
 * line reset shift the JTAG-to-SWD sequence and the DP never enters SWD. */
static int s_seq_variant = 3;

void swd_bitbang_set_sequence(int variant)
{
    if (variant < 0 || variant > 3) {
        variant = 0;
    }
    s_seq_variant = variant;
}

int swd_bitbang_sequence(void)
{
    return s_seq_variant;
}

void swd_bitbang_set_turnaround(int cycles)
{
    if (cycles < 1) {
        cycles = 1;
    }
    if (cycles > 8) {
        cycles = 8;
    }
    s_turnaround = cycles;
}

int swd_bitbang_turnaround(void)
{
    return s_turnaround;
}

void swd_bitbang_set_sample_phase(int phase)
{
    if (phase < 0 || phase > 2) {
        phase = 0;
    }
    s_sample_phase = phase;
}

int swd_bitbang_sample_phase(void)
{
    return s_sample_phase;
}

static void apply_drive(void)
{
    gpio_drive_cap_t cap = GPIO_DRIVE_CAP_2; /* -1: SDK/default 20 mA */
    switch (s_drive_cap) {
    case 0:
        cap = GPIO_DRIVE_CAP_0;
        break;
    case 1:
        cap = GPIO_DRIVE_CAP_1;
        break;
    case 3:
        cap = GPIO_DRIVE_CAP_3;
        break;
    default:
        break;
    }
    (void)gpio_set_drive_capability(SWDIO_GPIO, cap);
    (void)gpio_set_drive_capability(SWCLK_GPIO, cap);
}

void swd_bitbang_set_drive(int cap)
{
    if (cap < -1 || cap > 3) {
        cap = -1;
    }
    s_drive_cap = cap;
    apply_drive();
}

int swd_bitbang_drive(void)
{
    return s_drive_cap;
}

void swd_bitbang_set_idle_clocks(int clocks)
{
    if (clocks < 0) {
        clocks = 0;
    }
    if (clocks > 64) {
        clocks = 64;
    }
    s_idle_clocks = clocks;
}

int swd_bitbang_idle_clocks(void)
{
    return s_idle_clocks;
}

/* Direct register writes: gpio_set_level()/dedic_gpio_bundle_write() are
 * function calls whose combined overhead (~335 ns per half period) capped
 * the clock near 1.4 MHz. One store to the W1TS/W1TC register per edge
 * removes that, leaving the calibrated delay loop to set the period. */
static inline IRAM_ATTR void pin_write(uint32_t gpio, int level)
{
    if (level) {
        REG_WRITE(GPIO_OUT_W1TS_REG, 1u << gpio);
    } else {
        REG_WRITE(GPIO_OUT_W1TC_REG, 1u << gpio);
    }
}

/* SWCLK is dedicated output channel 0, SWDIO is dedicated output channel 1.
 * Both are driven with one Xtensa instruction per write (no APB latency).
 * SWDIO also needs to be released during the ACK/data-read phases: the pad is
 * switched to open-drain (driving 1 releases it, the target's pull-up holds
 * the line high), and back to push-pull for the host-driven phases. */
static inline IRAM_ATTR void clk_high(void)
{
    dedic_gpio_cpu_ll_write_mask(0x1u, 0x1u);
}

static inline IRAM_ATTR void clk_low(void)
{
    dedic_gpio_cpu_ll_write_mask(0x1u, 0x0u);
}

static inline IRAM_ATTR void swdio_write(int level)
{
    dedic_gpio_cpu_ll_write_mask(0x2u, (uint32_t)(level & 1) << 1);
}

/* Sampling uses the GPIO_IN register: ee.get_gpio_in measured slower. */
static inline IRAM_ATTR int swdio_read(void)
{
    return (int)((REG_READ(GPIO_IN_REG) >> SWDIO_GPIO) & 1u);
}

static inline IRAM_ATTR void nrst_write(int level)
{
    pin_write(NRESET_GPIO, level);
}

/* Direct register access: gpio_set_direction() costs ~1.7 us per call on this
 * pin (RTC IO path), which is longer than a bit period at 1 MHz. The input
 * path stays enabled from gpio_config(). */
/* The SWDIO pad is always routed to dedicated output channel 1. "Input" is
 * implemented as open-drain with a 1 driven: the pad releases and the
 * target's pull-up holds the line high, so the target can drive the
 * ACK/data phases. "Output" switches the pad back to push-pull. */
static inline IRAM_ATTR void io_output(void)
{
    gpio_ll_od_disable(&GPIO, SWDIO_GPIO);
}

static inline IRAM_ATTR void io_input(void)
{
    swdio_write(1);
    gpio_ll_od_enable(&GPIO, SWDIO_GPIO);
}

/* Busy-wait for one half period with a tight in-RAM loop, matching the
 * CMSIS-DAP reference: a phase is never shorter than the nominal half period,
 * and the code path does not touch flash. */
static inline IRAM_ATTR void delay_half(void)
{
    uint32_t n = s_half_iters;
    if (n == 0) {
        return;
    }
    __asm__ volatile(
        "1:\n\t"
        "addi.n %0, %0, -1\n\t"
        "bnez %0, 1b\n"
        : "+r"(n));
}

static inline void restart_clock(void)
{
}

/* Timing follows the CMSIS-DAP SW_DP.c reference:
 *
 *   SW_CLOCK_CYCLE: SWCLK low, delay, SWCLK high, delay
 *   SW_WRITE_BIT:   drive SWDIO, SWCLK low, delay, SWCLK high, delay
 *   SW_READ_BIT:    SWCLK low, delay, sample SWDIO, SWCLK high, delay
 *
 * The clock rests high between transfers and the target samples on the
 * rising edge at the end of each cycle. */
static inline IRAM_ATTR void sw_clock_cycle(void)
{
    clk_low();
    delay_half();
    clk_high();
    delay_half();
}

static inline IRAM_ATTR void sw_write_bit(int bit)
{
    /* SWDIO=bit and SWCLK=low in one instruction, then SWCLK=high. Both are
     * CPU instructions, so the data is ordered before the clock edge. */
    dedic_gpio_cpu_ll_write_mask(0x3u, (uint32_t)(bit & 1) << 1);
    delay_half();
    dedic_gpio_cpu_ll_write_mask(0x1u, 0x1u);
    delay_half();
}

/* `phase` is sampled once per transfer; taking it as an argument keeps the
 * global out of the per-bit path. */
static inline IRAM_ATTR int sw_read_bit(int phase)
{
    clk_low();
    if (phase == 0) {
        delay_half();
        int bit = (int)((REG_READ(GPIO_IN_REG) >> SWDIO_GPIO) & 1u);
        clk_high();
        delay_half();
        return bit;
    }
    if (phase == 1) {
        int bit = (int)((REG_READ(GPIO_IN_REG) >> SWDIO_GPIO) & 1u);
        delay_half();
        clk_high();
        delay_half();
        return bit;
    }
    delay_half();
    clk_high();
    int bit = (int)((REG_READ(GPIO_IN_REG) >> SWDIO_GPIO) & 1u);
    delay_half();
    return bit;
}

/* CMSIS-DAP idle cycles: SWDIO driven low for n clocks, then parked high. */
static inline IRAM_ATTR void apply_idle_clocks(void)
{
    int n = s_idle_clocks;
    if (n <= 0) {
        return;
    }
    swdio_write(0);
    for (int i = 0; i < n; i++) {
        sw_clock_cycle();
    }
    swdio_write(1);
}
void swd_bitbang_set_clock(uint32_t hz)
{
    if (hz < 10000u) {
        hz = 10000u;
    }
    if (hz > 10000000u) {
        hz = 10000000u;
    }

    uint32_t cpu_hz = 0;
    if (esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU,
                                     ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED,
                                     &cpu_hz) != ESP_OK ||
        cpu_hz == 0) {
        cpu_hz = (uint32_t)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 1000000u;
    }

    uint32_t half = cpu_hz / (2u * hz);
    if (half < 2u) {
        half = 2u;
    }
    s_half_cycles = half;
    /* Measured with direct register writes: one loop iteration costs ~4 CPU
     * cycles and each half period carries ~16 CPU cycles of fixed overhead
     * (two register stores, loop setup and branches). The overhead is a
     * cycle count, not a time: fitting it as cpu_hz/1e7 made the 240 MHz
     * build run ~7% fast. With a constant the clock stays within a few
     * percent from 10 kHz up to the saturation point (~5.9 MHz at
     * 240 MHz). */
    const uint32_t overhead = 12u;
    if (half > overhead + 4u) {
        s_half_iters = (half - overhead + 2u) / 4u;
    } else {
        s_half_iters = 1u;
    }
    s_clock_hz = hz;
    s_cpu_hz = cpu_hz;
}

uint32_t swd_bitbang_clock(void)
{
    return s_clock_hz;
}

/* Route SWCLK to dedicated output channel 0 and SWDIO to dedicated input
 * channel 0. This firmware is the only dedicated-GPIO user on the node, so
 * channel 0 of each direction is free; dedicated GPIO is per-core, and the
 * SWD worker is pinned to core 1. The register clock must be enabled once on
 * ESP32-S3 (SOC_DEDIC_PERIPH_ALWAYS_ENABLE is not set). */
static void dedic_pins_setup(void)
{
    if (!s_dedic_clk_on) {
        PERIPH_RCC_ATOMIC() {
            dedic_gpio_ll_enable_bus_clock(true);
            dedic_gpio_ll_reset_register();
        }
        s_dedic_clk_on = true;
    }
    const int core = esp_cpu_get_core_id();
    const int out_sig_clk =
        dedic_gpio_periph_signals.cores[core].out_sig_per_channel[0];
    const int out_sig_io =
        dedic_gpio_periph_signals.cores[core].out_sig_per_channel[1];
    esp_rom_gpio_connect_out_signal(SWCLK_GPIO, out_sig_clk, false, false);
    esp_rom_gpio_connect_out_signal(SWDIO_GPIO, out_sig_io, false, false);
    gpio_input_enable(SWDIO_GPIO);
}

void swd_bitbang_init(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << SWDIO_GPIO,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    const gpio_config_t out = {
        .pin_bit_mask = (1ULL << SWCLK_GPIO) | (1ULL << NRESET_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&out));

    if (s_nrst_float) {
        /* Leave the reset pin alone (input, no pulls). Some targets share
         * NRST with a supervisor or another debugger and must not be driven
         * when only SWD is used. */
        const gpio_config_t nrst_in = {
            .pin_bit_mask = 1ULL << NRESET_GPIO,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&nrst_in));
    }

    dedic_pins_setup();
    clk_high();  /* clock idles high */
    io_input();  /* SWDIO released (open-drain), target pull-up holds it high */
    if (!s_nrst_float) {
        nrst_write((int)s_nrst);
    }
    apply_drive();
    s_pins_ok = true;

    if (!s_inited) {
        s_inited = true;
        swd_bitbang_set_clock(CONFIG_WL_SWD_CLOCK_HZ);
        ESP_LOGI(TAG, "pins: SWDIO %d, SWCLK %d, nRESET %d, clock %lu Hz "
                      "(cpu %lu Hz, half %lu cycles, drive %d)",
                 SWDIO_GPIO, SWCLK_GPIO, NRESET_GPIO,
                 (unsigned long)s_clock_hz, (unsigned long)s_cpu_hz,
                 (unsigned long)s_half_cycles, s_drive_cap);
    }
}

void swd_line_reset(void)
{
    portENTER_CRITICAL(&s_xfer_mux);
    restart_clock();
    io_output();
    swdio_write(1);
    for (int i = 0; i < 56; i++) {
        sw_clock_cycle();
    }
    if (s_seq_variant != 3) {
        swdio_write(0);
        for (int i = 0; i < 4; i++) {
            sw_clock_cycle();
        }
    }
    portEXIT_CRITICAL(&s_xfer_mux);
}

void swd_jtag_to_swd(void)
{
    if (s_switch_order == 2) {
        return;
    }
    portENTER_CRITICAL(&s_xfer_mux);
    restart_clock();
    io_output();
    for (int i = 0; i < 16; i++) {
        int idx = (s_switch_order == 1) ? (15 - i) : i;
        sw_write_bit((0xE79Eu >> idx) & 1u);
    }
    portEXIT_CRITICAL(&s_xfer_mux);
}

void swd_bitbang_set_switch_order(int order)
{
    s_switch_order = order;
}

void swd_idle_clocks(int clocks)
{
    portENTER_CRITICAL(&s_xfer_mux);
    restart_clock();
    io_output();
    swdio_write(0);
    for (int i = 0; i < clocks; i++) {
        sw_clock_cycle();
    }
    portEXIT_CRITICAL(&s_xfer_mux);
}

void swd_idle_clocks_high(int clocks)
{
    portENTER_CRITICAL(&s_xfer_mux);
    restart_clock();
    io_output();
    swdio_write(1);
    for (int i = 0; i < clocks; i++) {
        sw_clock_cycle();
    }
    portEXIT_CRITICAL(&s_xfer_mux);
}

void swd_bitbang_write_bits(const uint8_t *data, uint32_t nbits)
{
    if (data == NULL || nbits == 0) {
        return;
    }
    swd_bitbang_init();
    if (!s_pins_ok) {
        return;
    }
    portENTER_CRITICAL(&s_xfer_mux);
    io_output();
    for (uint32_t i = 0; i < nbits; i++) {
        sw_write_bit((int)((data[i >> 3] >> (i & 7u)) & 1u));
    }
    swdio_write(1);
    io_input();
    portEXIT_CRITICAL(&s_xfer_mux);
}

void swd_bitbang_read_bits(uint8_t *data, uint32_t nbits)
{
    if (data == NULL || nbits == 0) {
        return;
    }
    swd_bitbang_init();
    if (!s_pins_ok) {
        return;
    }
    const uint32_t bytes = (nbits + 7u) / 8u;
    for (uint32_t i = 0; i < bytes; i++) {
        data[i] = 0;
    }
    const int phase = s_sample_phase;
    portENTER_CRITICAL(&s_xfer_mux);
    io_input();
    for (uint32_t i = 0; i < nbits; i++) {
        if (sw_read_bit(phase)) {
            data[i >> 3] |= (uint8_t)(1u << (i & 7u));
        }
    }
    io_output();
    swdio_write(1);
    portEXIT_CRITICAL(&s_xfer_mux);
}


void swd_target_reset(void)
{
    swd_bitbang_init();
    swd_bitbang_set_reset(true);
    esp_rom_delay_us(10000);
    swd_bitbang_set_reset(false);
    esp_rom_delay_us(50000);
}

void swd_bitbang_set_reset(bool asserted)
{
    if (s_nrst_float) {
        return; /* the reset pin is deliberately left as an input */
    }
    swd_bitbang_init();
    s_nrst = asserted ? 0u : 1u;
    nrst_write((int)s_nrst);
}

void swd_bitbang_set_nrst_float(bool floating)
{
    if (floating == s_nrst_float) {
        return;
    }
    s_nrst_float = floating;
    if (!floating) {
        s_nrst = 1u;
    }
    swd_bitbang_init(); /* reconfigures the reset pin for the new mode */
}

bool swd_bitbang_nrst_floating(void)
{
    return s_nrst_float;
}

bool swd_bitbang_reset_asserted(void)
{
    return s_nrst == 0u && !s_nrst_float;
}

uint32_t swd_bitbang_nrst_read(void)
{
    swd_bitbang_init();
    gpio_input_enable(NRESET_GPIO);
    return (uint32_t)gpio_get_level(NRESET_GPIO);
}

static int swd_xfer_locked(uint8_t req, uint32_t *data, bool write)
{
    if (!s_pins_ok) {
        return SWD_XFER_ERROR;
    }
    if ((req & 0x01u) == 0 || (req & 0x80u) == 0) {
        return SWD_XFER_ERROR;
    }

    restart_clock();

    const int phase = s_sample_phase;

    /* Packet request */
    io_output();
    for (int i = 0; i < 8; i++) {
        sw_write_bit((req >> i) & 1u);
    }

    /* Turnaround */
    io_input();
    for (int n = 0; n < s_turnaround; n++) {
        sw_clock_cycle();
    }

    /* Acknowledge */
    uint32_t ack = 0;
    for (int i = 0; i < 3; i++) {
        ack |= (uint32_t)sw_read_bit(phase) << i;
    }
    s_last_ack = ack;

    if (ack == 1u) {
        if (write) {
            for (int n = 0; n < s_turnaround; n++) {
                sw_clock_cycle();
            }
            io_output();

            uint32_t value = *data;
            uint32_t parity = 0;
            for (int i = 0; i < 32; i++) {
                uint32_t b = (value >> i) & 1u;
                sw_write_bit((int)b);
                parity += b;
            }
            sw_write_bit((int)(parity & 1u));
            swdio_write(1);
            apply_idle_clocks();
            return SWD_ACK_OK;
        }

        uint32_t value = 0;
        uint32_t parity = 0;
        for (int i = 0; i < 32; i++) {
            uint32_t b = (uint32_t)sw_read_bit(phase);
            value |= b << i;
            parity += b;
        }
        uint32_t p = (uint32_t)sw_read_bit(phase);
        for (int n = 0; n < s_turnaround; n++) {
            sw_clock_cycle();
        }
        io_output();
        swdio_write(1);
        if ((parity & 1u) != p) {
            return SWD_XFER_ERROR;
        }
        apply_idle_clocks();
        *data = value;
        return SWD_ACK_OK;
    }

    if (ack == 2u || ack == 4u) {
        /* WAIT / FAULT: clock the ignored data phase so the target stays in
         * sync, then park the line. */
        int clock_data = (ack == 2u) || s_fault_phase;
        if (!write) {
            io_input();
            if (clock_data) {
                for (int i = 0; i < 33; i++) {
                    sw_clock_cycle();
                }
            }
            for (int n = 0; n < s_turnaround; n++) {
                sw_clock_cycle();
            }
            io_output();
        } else {
            for (int n = 0; n < s_turnaround; n++) {
                sw_clock_cycle();
            }
            io_output();
            if (clock_data) {
                swdio_write(0);
                for (int i = 0; i < 33; i++) {
                    sw_clock_cycle();
                }
            }
        }
        swdio_write(1);
        return ack == 2u ? SWD_ACK_WAIT : SWD_ACK_FAULT;
    }

    /* Protocol error */
    io_input();
    for (int i = 0; i < s_turnaround + 33; i++) {
        sw_clock_cycle();
    }
    io_output();
    swdio_write(1);
    return SWD_XFER_ERROR;
}

int swd_xfer(uint8_t req, uint32_t *data, bool write)
{
    /* The bit-bang is timing critical: a single tick or WiFi interrupt in
     * the middle of a transfer shifts a phase. Keep interrupts off for the
     * duration of one transfer (tens of microseconds at 1 MHz). */
    portENTER_CRITICAL(&s_xfer_mux);
    int rc = swd_xfer_locked(req, data, write);
    portEXIT_CRITICAL(&s_xfer_mux);
    return rc;
}

#define BLOCK_WAIT_RETRIES 50u
#define BLOCK_WAIT_DELAY_US 2u

static uint32_t s_block_waits;

uint32_t swd_bitbang_block_waits(void)
{
    return s_block_waits;
}

void swd_bitbang_reset_block_waits(void)
{
    s_block_waits = 0;
}

int swd_xfer_read_block(uint8_t req, uint32_t *values, size_t count,
                        size_t *done)
{
    if (done != NULL) {
        *done = 0;
    }
    if (!s_pins_ok || values == NULL || count == 0) {
        return s_pins_ok ? SWD_ACK_OK : SWD_XFER_ERROR;
    }

    size_t i = 0;
    int rc = SWD_ACK_OK;
    /* One critical section for the whole block: the per-word lock/unlock plus
     * the transfer() wrapper was a large share of the word time at high
     * clocks. 32 words is ~0.4 ms at 3.9 MHz and ~1.5 ms at 1 MHz. */
    portENTER_CRITICAL(&s_xfer_mux);
    for (; i < count; i++) {
        int ack = SWD_XFER_ERROR;
        for (uint32_t t = 0; t <= BLOCK_WAIT_RETRIES; t++) {
            ack = swd_xfer_locked(req, &values[i], false);
            if (ack != SWD_ACK_WAIT) {
                break;
            }
            s_block_waits++;
            esp_rom_delay_us(BLOCK_WAIT_DELAY_US);
        }
        if (ack != SWD_ACK_OK) {
            rc = ack;
            break;
        }
    }
    portEXIT_CRITICAL(&s_xfer_mux);

    if (done != NULL) {
        *done = i;
    }
    return rc;
}

int swd_xfer_write_block(uint8_t req, const uint32_t *values, size_t count,
                         size_t *done)
{
    if (done != NULL) {
        *done = 0;
    }
    if (!s_pins_ok || values == NULL || count == 0) {
        return s_pins_ok ? SWD_ACK_OK : SWD_XFER_ERROR;
    }

    size_t i = 0;
    int rc = SWD_ACK_OK;
    portENTER_CRITICAL(&s_xfer_mux);
    for (; i < count; i++) {
        uint32_t value = values[i];
        int ack = SWD_XFER_ERROR;
        for (uint32_t t = 0; t <= BLOCK_WAIT_RETRIES; t++) {
            ack = swd_xfer_locked(req, &value, true);
            if (ack != SWD_ACK_WAIT) {
                break;
            }
            s_block_waits++;
            esp_rom_delay_us(BLOCK_WAIT_DELAY_US);
        }
        if (ack != SWD_ACK_OK) {
            rc = ack;
            break;
        }
    }
    portEXIT_CRITICAL(&s_xfer_mux);

    if (done != NULL) {
        *done = i;
    }
    return rc;
}

uint32_t swd_last_ack(void)
{
    return s_last_ack;
}

int swd_bitbang_capture(uint8_t req, char *out, int count)
{
    if (out == NULL || count <= 0) {
        return 0;
    }
    swd_bitbang_init();

    restart_clock();
    io_output();
    for (int i = 0; i < 8; i++) {
        sw_write_bit((req >> i) & 1u);
    }

    io_input();
    for (int t = 0; t < s_turnaround; t++) {
        sw_clock_cycle();
    }

    int n = 0;
    const int phase = s_sample_phase;
    for (; n < count; n++) {
        out[n] = sw_read_bit(phase) ? '1' : '0';
    }
    out[n] = '\0';

    io_output();
    swdio_write(1);
    return n;
}

void swd_bitbang_diag(uint32_t *pullup_level, uint32_t *pulldown_level)
{
    swd_bitbang_init();
    io_input();

    gpio_set_pull_mode(SWDIO_GPIO, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(2000);
    uint32_t up = (uint32_t)gpio_get_level(SWDIO_GPIO);

    gpio_set_pull_mode(SWDIO_GPIO, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(2000);
    uint32_t down = (uint32_t)gpio_get_level(SWDIO_GPIO);

    gpio_set_pull_mode(SWDIO_GPIO, GPIO_PULLUP_ONLY);

    if (pullup_level != NULL) {
        *pullup_level = up;
    }
    if (pulldown_level != NULL) {
        *pulldown_level = down;
    }
}

uint32_t swd_bitbang_output_enable(void)
{
    swd_bitbang_init();
    io_input();
    /* 1 = pad driving (push-pull), 0 = released (open-drain). */
    return GPIO.pin[SWDIO_GPIO].pad_driver ? 0u : 1u;
}

uint32_t swd_bitbang_output_enable_set(void)
{
    swd_bitbang_init();
    io_output();
    uint32_t en = GPIO.pin[SWDIO_GPIO].pad_driver ? 0u : 1u;
    io_input();
    return en;
}


int swd_bitbang_tx_check(uint8_t req, char *out, int count)
{
    if (out == NULL || count <= 0) {
        return 0;
    }
    if (count > 8) {
        count = 8;
    }
    swd_bitbang_init();
    portENTER_CRITICAL(&s_xfer_mux);
    io_output();
    for (int i = 0; i < count; i++) {
        sw_write_bit((req >> i) & 1u);
        out[i] = swdio_read() ? '1' : '0';
    }
    out[count] = '\0';
    swdio_write(1);
    portEXIT_CRITICAL(&s_xfer_mux);
    return count;
}

uint32_t swd_bitbang_dir_ns(void)
{
    swd_bitbang_init();
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < 1000; i++) {
        io_output();
        io_input();
    }
    int64_t dt_us = esp_timer_get_time() - t0;
    /* 1000 pairs in dt_us -> dt_us ns per pair. */
    return (uint32_t)dt_us;
}

int swd_bitbang_clk_check(int cycles)
{
    swd_bitbang_init();
    if (cycles <= 0) {
        cycles = 100;
    }

    /* The bundle enables output only; turn the input path on so the pin can
     * be read back. */
    gpio_input_enable(SWCLK_GPIO);

    int bad = 0;
    for (int i = 0; i < cycles; i++) {
        clk_low();
        esp_rom_delay_us(50);
        if (gpio_get_level(SWCLK_GPIO) != 0) {
            bad++;
        }
        clk_high();
        esp_rom_delay_us(50);
        if (gpio_get_level(SWCLK_GPIO) == 0) {
            bad++;
        }
    }

    return bad;
}

void swd_bitbang_drive_test(uint32_t *low_level, uint32_t *high_level)
{
    swd_bitbang_init();

    /* Drive through the dedicated output channel (the pad is routed there). */
    io_output();
    swdio_write(0);
    esp_rom_delay_us(100);
    uint32_t low = (uint32_t)gpio_get_level(SWDIO_GPIO);
    swdio_write(1);
    esp_rom_delay_us(100);
    uint32_t high = (uint32_t)gpio_get_level(SWDIO_GPIO);
    io_input();

    if (low_level != NULL) {
        *low_level = low;
    }
    if (high_level != NULL) {
        *high_level = high;
    }
}

void swd_bitbang_clock_out(uint32_t hz, uint32_t duration_ms)
{
    swd_bitbang_init();
    if (hz < 100u) {
        hz = 100u;
    }
    if (hz > 1000000u) {
        hz = 1000000u;
    }
    uint32_t half_us = 1000000u / (2u * hz);
    if (half_us == 0) {
        half_us = 1;
    }
    if (duration_ms > 10000u) {
        duration_ms = 10000u;
    }
    uint32_t cycles = (uint32_t)(((uint64_t)hz * duration_ms) / 1000u);
    for (uint32_t i = 0; i < cycles; i++) {
        clk_low();
        esp_rom_delay_us(half_us);
        clk_high();
        esp_rom_delay_us(half_us);
    }
}

void swd_bitbang_io_out(uint32_t hz, uint32_t duration_ms)
{
    swd_bitbang_init();
    if (hz < 100u) {
        hz = 100u;
    }
    if (hz > 1000000u) {
        hz = 1000000u;
    }
    uint32_t half_us = 1000000u / (2u * hz);
    if (half_us == 0) {
        half_us = 1;
    }
    if (duration_ms > 10000u) {
        duration_ms = 10000u;
    }
    uint32_t cycles = (uint32_t)(((uint64_t)hz * duration_ms) / 1000u);
    io_output();
    for (uint32_t i = 0; i < cycles; i++) {
        swdio_write(0);
        esp_rom_delay_us(half_us);
        swdio_write(1);
        esp_rom_delay_us(half_us);
    }
    swdio_write(1);
}

int swd_bitbang_loopback(int cycles)
{
    swd_bitbang_init();
    if (cycles <= 0) {
        cycles = 100;
    }

    io_input();
    gpio_set_pull_mode(SWDIO_GPIO, GPIO_PULLDOWN_ONLY);

    int bad = 0;
    for (int i = 0; i < cycles; i++) {
        clk_low();
        esp_rom_delay_us(20);
        if (gpio_get_level(SWDIO_GPIO) != 0) {
            bad++;
        }
        clk_high();
        esp_rom_delay_us(20);
        if (gpio_get_level(SWDIO_GPIO) == 0) {
            bad++;
        }
    }

    gpio_set_pull_mode(SWDIO_GPIO, GPIO_PULLUP_ONLY);
    return bad;
}

static int measure_mv(int gpio, int pull) /* pull: 1 = up, -1 = down, 0 = none */
{
    adc_unit_t unit = ADC_UNIT_1;
    adc_channel_t channel = ADC_CHANNEL_0;
    if (adc_oneshot_io_to_channel(gpio, &unit, &channel) != ESP_OK) {
        return -1;
    }
    if (unit != ADC_UNIT_1) {
        return -1;
    }

    adc_oneshot_unit_handle_t adc = NULL;
    const adc_oneshot_unit_init_cfg_t unit_cfg = {.unit_id = ADC_UNIT_1};
    if (adc_oneshot_new_unit(&unit_cfg, &adc) != ESP_OK) {
        return -1;
    }

    const adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_oneshot_config_channel(adc, channel, &chan_cfg) != ESP_OK) {
        adc_oneshot_del_unit(adc);
        return -1;
    }

    /* configure_channel leaves the pad floating; one internal pull forms a
     * divider with whatever the target has on the line. Disable both internal
     * pulls first: SWDIO keeps a pull-up from gpio_config() and leaving it on
     * would fake a target pull-up in the measurement. */
    gpio_pullup_dis(gpio);
    gpio_pulldown_dis(gpio);
    if (pull > 0) {
        gpio_pullup_en(gpio);
    } else if (pull < 0) {
        gpio_pulldown_en(gpio);
    }
    esp_rom_delay_us(5000);

    int sum = 0;
    int n = 0;
    for (int i = 0; i < 8; i++) {
        int raw = 0;
        if (adc_oneshot_read(adc, channel, &raw) == ESP_OK) {
            sum += raw;
            n++;
        }
    }

    adc_oneshot_del_unit(adc);
    gpio_pullup_dis(gpio);
    gpio_pulldown_dis(gpio);

    return n > 0 ? (sum / n) * 3300 / 4095 : -1;
}

int swd_bitbang_nrst_mv(void)
{
    swd_bitbang_init();
    bool was_float = s_nrst_float;
    uint32_t nrst = s_nrst;

    if (!was_float) {
        s_nrst_float = true;
        swd_bitbang_init(); /* NRESET as input, no pulls */
    }
    int mv = measure_mv(NRESET_GPIO, 0);

    s_nrst_float = was_float;
    s_nrst = nrst;
    swd_bitbang_init(); /* the ADC took the pad; restore the pin modes */
    return mv;
}

void swd_bitbang_voltage(int *swdio_mv, int *swclk_mv)
{
    swd_bitbang_init();

    /* SWDIO: our pull-down against the target's pull-up.
     * SWCLK: our pull-up against the target's pull-down. */
    int io = measure_mv(SWDIO_GPIO, -1);
    int clk = measure_mv(SWCLK_GPIO, 1);

    /* The ADC took over both pads; restore the GPIO modes. */
    swd_bitbang_init();

    if (swdio_mv != NULL) {
        *swdio_mv = io;
    }
    if (swclk_mv != NULL) {
        *swclk_mv = clk;
    }
}
