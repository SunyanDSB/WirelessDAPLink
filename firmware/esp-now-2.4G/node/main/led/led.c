#include "led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

#include "net/link.h"
#include "net/pair.h"

#define LED_HOLD_MS 300 /* data idle before returning to connected state */
#define LED_POLL_MS 20

#ifdef CONFIG_WL_LED_ACTIVE_HIGH
#define LED_ACTIVE_HIGH 1
#else
#define LED_ACTIVE_HIGH 0
#endif

static const char *TAG = "led";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile int32_t s_active_until;
static bool s_level;

static int32_t now_ms(void)
{
    return (int32_t)(esp_timer_get_time() / 1000);
}

static void set_level(bool on)
{
    bool changed = false;

    taskENTER_CRITICAL(&s_lock);
    if (s_level != on) {
        s_level = on;
        changed = true;
    }
    taskEXIT_CRITICAL(&s_lock);
    if (changed) {
        const bool high = LED_ACTIVE_HIGH ? on : !on;
        gpio_set_level(CONFIG_WL_LED_GPIO, high ? 1 : 0);
    }
}

static void toggle(void)
{
    bool lvl;

    taskENTER_CRITICAL(&s_lock);
    s_level = !s_level;
    lvl = s_level;
    taskEXIT_CRITICAL(&s_lock);
    const bool high = LED_ACTIVE_HIGH ? lvl : !lvl;
    gpio_set_level(CONFIG_WL_LED_GPIO, high ? 1 : 0);
}

static bool connected(void)
{
    return pair_is_paired() && link_bridge_online();
}

static void poll_cb(void *arg)
{
    (void)arg;

    if (!connected()) {
        set_level(true); /* unpaired: solid on */
        return;
    }
    if ((int32_t)(now_ms() - s_active_until) >= 0) {
        set_level(false); /* connected, idle: off */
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

    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_WL_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    /* Unpaired default is solid on. */
    gpio_set_level(CONFIG_WL_LED_GPIO, LED_ACTIVE_HIGH ? 1 : 0);
    s_level = true;

    const esp_timer_create_args_t timer_args = {
        .callback = poll_cb,
        .name = "wl_led",
    };
    esp_timer_handle_t timer;
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, LED_POLL_MS * 1000));

    ESP_LOGI(TAG, "LED on GPIO%d", CONFIG_WL_LED_GPIO);
}
