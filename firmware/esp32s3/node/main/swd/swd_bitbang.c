#include "swd/swd_bitbang.h"

#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_clk_tree.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "sdkconfig.h"
#include "soc/clk_tree_defs.h"
#include "soc/gpio_reg.h"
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

/* Bundle value: bit0 = SWCLK, bit1 = nRESET. nRESET is kept high. */
#define CLK_LOW_VALUE 0x2u
#define CLK_HIGH_VALUE 0x3u
#define NRST_LOW_VALUE 0x0u
#define BUNDLE_MASK 0x3u

static dedic_gpio_bundle_handle_t s_bundle;
static uint32_t s_half_cycles;
static uint32_t s_next_edge;
static uint32_t s_clock_hz;
static uint32_t s_cpu_hz;
static uint32_t s_last_ack;
static int s_switch_order;
static int s_sample_mode; /* 0 = mid-high, 1 = before the rise, 2 = right after */

static inline void bundle_write(uint32_t value)
{
    dedic_gpio_bundle_write(s_bundle, BUNDLE_MASK, value);
}

static inline void clk_high(void)
{
    bundle_write(CLK_HIGH_VALUE);
}

static inline void clk_low(void)
{
    bundle_write(CLK_LOW_VALUE);
}

static inline void io_output(void)
{
    gpio_set_direction(SWDIO_GPIO, GPIO_MODE_OUTPUT);
}

static inline void io_input(void)
{
    gpio_set_direction(SWDIO_GPIO, GPIO_MODE_INPUT);
}

/* Busy-wait until the next scheduled edge. Absolute deadlines keep the
 * average clock exact; if an interrupt stretched a phase past a whole half
 * period the schedule is restarted instead of emitting a burst of short
 * cycles to catch up. */
static inline void wait_edge(void)
{
    if (s_half_cycles == 0) {
        return;
    }
    uint32_t now = esp_cpu_get_cycle_count();
    if ((int32_t)(now - s_next_edge) > (int32_t)s_half_cycles) {
        s_next_edge = now + s_half_cycles;
        return;
    }
    while ((int32_t)(esp_cpu_get_cycle_count() - s_next_edge) < 0) {
    }
    s_next_edge += s_half_cycles;
}

static inline void restart_clock(void)
{
    s_next_edge = esp_cpu_get_cycle_count();
}

/* All edges follow the same shape: low phase, rising edge, high phase,
 * falling edge. Data changes at the falling edge, so it is stable for a full
 * half period before the target samples it on the next rising edge. */
static inline void write_bit(int bit)
{
    gpio_set_level(SWDIO_GPIO, bit);
    wait_edge(); /* low phase: data settles */
    clk_high();
    wait_edge();
    clk_low();
}

static inline int read_bit(void)
{
    wait_edge();
    if (s_sample_mode == 1) {
        int bit = gpio_get_level(SWDIO_GPIO);
        clk_high();
        wait_edge();
        clk_low();
        return bit;
    }
    clk_high();
    if (s_sample_mode == 2) {
        int bit = gpio_get_level(SWDIO_GPIO);
        wait_edge();
        clk_low();
        return bit;
    }
    wait_edge();
    int bit = gpio_get_level(SWDIO_GPIO);
    clk_low();
    return bit;
}

/* A clock while the host does not drive SWDIO (turnaround). */
static inline void clock_pulse(void)
{
    wait_edge();
    clk_high();
    wait_edge();
    clk_low();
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
    s_clock_hz = hz;
    s_cpu_hz = cpu_hz;
}

uint32_t swd_bitbang_clock(void)
{
    return s_clock_hz;
}

void swd_bitbang_init(void)
{
    if (s_bundle != NULL) {
        return;
    }

    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << SWDIO_GPIO,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    const int gpios[] = {SWCLK_GPIO, NRESET_GPIO};
    const dedic_gpio_bundle_config_t bundle_cfg = {
        .gpio_array = gpios,
        .array_size = sizeof(gpios) / sizeof(gpios[0]),
        .flags = {.out_en = 1},
    };
    ESP_ERROR_CHECK(dedic_gpio_new_bundle(&bundle_cfg, &s_bundle));

    bundle_write(CLK_LOW_VALUE); /* clock low, reset inactive */
    swd_bitbang_set_clock(CONFIG_WL_SWD_CLOCK_HZ);

    ESP_LOGI(TAG, "pins: SWDIO %d, SWCLK %d, nRESET %d, clock %lu Hz "
                  "(cpu %lu Hz, half %lu cycles)",
             SWDIO_GPIO, SWCLK_GPIO, NRESET_GPIO,
             (unsigned long)s_clock_hz, (unsigned long)s_cpu_hz,
             (unsigned long)s_half_cycles);
}

void swd_line_reset(void)
{
    restart_clock();
    io_output();
    gpio_set_level(SWDIO_GPIO, 1);
    for (int i = 0; i < 56; i++) {
        clock_pulse();
    }
    /* The line is left high: ADIv5 sends the JTAG-to-SWD sequence straight
     * after the 50+ high clocks. Idle cycles (SWDIO low) are added by the
     * caller once the switch sequence is done. */
}

void swd_jtag_to_swd(void)
{
    if (s_switch_order == 2) {
        return;
    }
    restart_clock();
    io_output();
    for (int i = 0; i < 16; i++) {
        int idx = (s_switch_order == 1) ? (15 - i) : i;
        write_bit((0xE79Eu >> idx) & 1u);
    }
}

void swd_bitbang_set_switch_order(int order)
{
    s_switch_order = order;
}

void swd_bitbang_set_sample_mode(int mode)
{
    s_sample_mode = mode;
}

void swd_idle_clocks(int clocks)
{
    restart_clock();
    io_output();
    gpio_set_level(SWDIO_GPIO, 0);
    for (int i = 0; i < clocks; i++) {
        clock_pulse();
    }
}

void swd_target_reset(void)
{
    swd_bitbang_init();
    bundle_write(NRST_LOW_VALUE);
    esp_rom_delay_us(10000);
    bundle_write(CLK_LOW_VALUE);
    esp_rom_delay_us(50000);
}

void swd_bitbang_set_reset(bool asserted)
{
    swd_bitbang_init();
    bundle_write(asserted ? NRST_LOW_VALUE : CLK_LOW_VALUE);
}

int swd_xfer(uint8_t req, uint32_t *data, bool write)
{
    if (s_bundle == NULL) {
        return SWD_XFER_ERROR;
    }
    if ((req & 0x01u) == 0 || (req & 0x80u) == 0) {
        return SWD_XFER_ERROR;
    }

    restart_clock();

    io_output();
    for (int i = 0; i < 8; i++) {
        write_bit((req >> i) & 1u);
    }

    /* Turnaround: release the line; the gap before the first ACK clock is
     * the turnaround period. */
    io_input();

    uint32_t ack = 0;
    for (int i = 0; i < 3; i++) {
        ack |= (uint32_t)read_bit() << i;
    }
    s_last_ack = ack;

    if (ack != 1u) {
        /* WAIT / FAULT / error: clock the ignored data phase so the target
         * keeps its transfer state machine in sync, then park the line. */
        for (int i = 0; i < 33; i++) {
            clock_pulse();
        }
        clock_pulse();
        io_output();
        gpio_set_level(SWDIO_GPIO, 1);
        clock_pulse();
        if (ack == 2u) {
            return SWD_ACK_WAIT;
        }
        if (ack == 4u) {
            return SWD_ACK_FAULT;
        }
        return SWD_XFER_ERROR;
    }

    if (write) {
        io_output();
        gpio_set_level(SWDIO_GPIO, 1);
        uint32_t value = *data;
        for (int i = 0; i < 32; i++) {
            write_bit((value >> i) & 1u);
        }
        write_bit((int)(__builtin_popcount(value) & 1u));
        gpio_set_level(SWDIO_GPIO, 1);
        clock_pulse();
        return SWD_ACK_OK;
    }

    uint32_t value = 0;
    int ones = 0;
    for (int i = 0; i < 32; i++) {
        int bit = read_bit();
        value |= (uint32_t)bit << i;
        ones += bit;
    }
    int parity = read_bit();
    clock_pulse(); /* trailing turnaround */
    io_output();
    gpio_set_level(SWDIO_GPIO, 1);
    clock_pulse();
    if ((ones & 1) != parity) {
        return SWD_XFER_ERROR;
    }
    *data = value;
    return SWD_ACK_OK;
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
        write_bit((req >> i) & 1u);
    }
    io_input();

    int n = 0;
    for (; n < count; n++) {
        out[n] = read_bit() ? '1' : '0';
    }
    out[n] = '\0';

    io_output();
    gpio_set_level(SWDIO_GPIO, 1);
    clock_pulse();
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
    return (REG_READ(GPIO_ENABLE_REG) >> SWDIO_GPIO) & 1u;
}

void swd_bitbang_drive_test(uint32_t *low_level, uint32_t *high_level)
{
    swd_bitbang_init();

    gpio_set_direction(SWDIO_GPIO, GPIO_MODE_INPUT_OUTPUT);
    gpio_set_level(SWDIO_GPIO, 0);
    esp_rom_delay_us(100);
    uint32_t low = (uint32_t)gpio_get_level(SWDIO_GPIO);
    gpio_set_level(SWDIO_GPIO, 1);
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
        clk_high();
        esp_rom_delay_us(half_us);
        clk_low();
        esp_rom_delay_us(half_us);
    }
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
        clk_high();
        esp_rom_delay_us(20);
        if (gpio_get_level(SWDIO_GPIO) == 0) {
            bad++;
        }
        clk_low();
        esp_rom_delay_us(20);
        if (gpio_get_level(SWDIO_GPIO) != 0) {
            bad++;
        }
    }

    gpio_set_pull_mode(SWDIO_GPIO, GPIO_PULLUP_ONLY);
    return bad;
}

static int measure_mv(int gpio, bool pull_up)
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
     * divider with whatever the target has on the line. */
    if (pull_up) {
        gpio_pullup_en(gpio);
    } else {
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

void swd_bitbang_voltage(int *swdio_mv, int *swclk_mv)
{
    swd_bitbang_init();

    /* SWDIO: our pull-down against the target's pull-up.
     * SWCLK: our pull-up against the target's pull-down. */
    int io = measure_mv(SWDIO_GPIO, false);
    int clk = measure_mv(SWCLK_GPIO, true);

    /* The ADC took over both pads; rebuild the GPIO and bundle setup. */
    dedic_gpio_del_bundle(s_bundle);
    s_bundle = NULL;
    swd_bitbang_init();

    if (swdio_mv != NULL) {
        *swdio_mv = io;
    }
    if (swclk_mv != NULL) {
        *swclk_mv = clk;
    }
}
