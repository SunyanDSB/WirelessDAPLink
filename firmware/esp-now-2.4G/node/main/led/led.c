#include "led.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

#include "net/link.h"
#include "net/pair.h"

#ifdef CONFIG_WL_LED_RGB
#include "driver/rmt_tx.h"
#else
#include "driver/gpio.h"
#endif

#define LED_HOLD_MS 300 /* data idle before returning to connected state */
#define LED_POLL_MS 20

#ifdef CONFIG_WL_LED_ACTIVE_HIGH
#define LED_ACTIVE_HIGH 1
#else
#define LED_ACTIVE_HIGH 0
#endif

#ifdef CONFIG_WL_LED_RGB
/* WS2812 bit timing in 0.1 us ticks: 0.3 us high / 0.9 us low is a 0,
 * 0.9 us high / 0.3 us low is a 1. */
#define WS2812_RES_HZ 10000000u
#define WS2812_T0H 3u
#define WS2812_T0L 9u
#define WS2812_T1H 9u
#define WS2812_T1L 3u

#define RGB_UNPAIRED 255u, 0u, 0u /* red */
#define RGB_ACTIVE 0u, 255u, 0u  /* green */
#define RGB_OFF 0u, 0u, 0u
#endif

static const char *TAG = "led";

typedef enum {
    LED_OFF,
    LED_ON,
    LED_UNPAIRED,
} led_state_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile int32_t s_active_until;
static bool s_level;

#ifdef CONFIG_WL_LED_RGB
static rmt_channel_handle_t s_rmt;
static rmt_encoder_handle_t s_encoder;
static uint8_t s_grb[3]; /* stays valid until the transfer finishes */
static uint8_t s_shown[3];
static bool s_shown_valid;
#endif

static int32_t now_ms(void)
{
    return (int32_t)(esp_timer_get_time() / 1000);
}

#ifdef CONFIG_WL_LED_RGB
static void rgb_init(void)
{
    const rmt_tx_channel_config_t tx = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = WS2812_RES_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 4,
        .gpio_num = CONFIG_WL_LED_GPIO,
    };
    ESP_ERROR_CHECK(rmt_new_tx_channel(&tx, &s_rmt));

    const rmt_bytes_encoder_config_t bytes = {
        .bit0 = {.level0 = 1, .duration0 = WS2812_T0H, .level1 = 0,
                 .duration1 = WS2812_T0L},
        .bit1 = {.level0 = 1, .duration0 = WS2812_T1H, .level1 = 0,
                 .duration1 = WS2812_T1L},
        .flags.msb_first = 1,
    };
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&bytes, &s_encoder));
    ESP_ERROR_CHECK(rmt_enable(s_rmt));
}

static void rgb_write(uint8_t r, uint8_t g, uint8_t b)
{
    if (s_shown_valid && s_shown[0] == g && s_shown[1] == r &&
        s_shown[2] == b) {
        return;
    }
    /* RMT reads s_grb asynchronously: wait for the previous frame (about
     * 30 us) before overwriting it. */
    (void)rmt_tx_wait_all_done(s_rmt, pdMS_TO_TICKS(5));
    s_grb[0] = g;
    s_grb[1] = r;
    s_grb[2] = b;

    const rmt_transmit_config_t cfg = {.loop_count = 0};
    if (rmt_transmit(s_rmt, s_encoder, s_grb, sizeof(s_grb), &cfg) == ESP_OK) {
        s_shown[0] = g;
        s_shown[1] = r;
        s_shown[2] = b;
        s_shown_valid = true;
    }
}
#endif

static void render(led_state_t state)
{
#ifdef CONFIG_WL_LED_RGB
    if (state == LED_UNPAIRED) {
        rgb_write(RGB_UNPAIRED);
    } else if (state == LED_ON) {
        rgb_write(RGB_ACTIVE);
    } else {
        rgb_write(RGB_OFF);
    }
#else
    const bool on = state != LED_OFF;
    const bool high = LED_ACTIVE_HIGH ? on : !on;
    gpio_set_level(CONFIG_WL_LED_GPIO, high ? 1 : 0);
#endif
}

/* Drive the LED and remember the logical level for the toggle rule. */
static void set_state(led_state_t state)
{
    taskENTER_CRITICAL(&s_lock);
    s_level = state != LED_OFF;
    taskEXIT_CRITICAL(&s_lock);
    render(state);
}

static void toggle(void)
{
    bool lvl;

    taskENTER_CRITICAL(&s_lock);
    s_level = !s_level;
    lvl = s_level;
    taskEXIT_CRITICAL(&s_lock);
    render(lvl ? LED_ON : LED_OFF);
}

static bool connected(void)
{
    return pair_is_paired() && link_bridge_online();
}

static void poll_cb(void *arg)
{
    (void)arg;

    if (!connected()) {
        set_state(LED_UNPAIRED); /* unpaired: solid red */
        return;
    }
    if ((int32_t)(now_ms() - s_active_until) >= 0) {
        set_state(LED_OFF); /* connected, idle: off */
    }
}

void led_activity(void)
{
    if (CONFIG_WL_LED_GPIO < 0 || !connected()) {
        return;
    }
    s_active_until = now_ms() + LED_HOLD_MS;
    toggle();
}

void led_init(void)
{
    if (CONFIG_WL_LED_GPIO < 0) {
        ESP_LOGI(TAG, "LED disabled");
        return;
    }

#ifdef CONFIG_WL_LED_RGB
    rgb_init();
#else
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_WL_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
#endif
    /* Unpaired default is solid on (red on an RGB LED). */
    s_level = true;
    render(LED_UNPAIRED);

    const esp_timer_create_args_t timer_args = {
        .callback = poll_cb,
        .name = "wl_led",
    };
    esp_timer_handle_t timer;
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, LED_POLL_MS * 1000));

#ifdef CONFIG_WL_LED_RGB
    ESP_LOGI(TAG, "WS2812 LED on GPIO%d", CONFIG_WL_LED_GPIO);
#else
    ESP_LOGI(TAG, "LED on GPIO%d", CONFIG_WL_LED_GPIO);
#endif
}
