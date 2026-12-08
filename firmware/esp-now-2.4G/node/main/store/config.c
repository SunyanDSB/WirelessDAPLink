#include "store/config.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#define TAG "cfg"
#define NVS_NS "wl"

static node_cfg_t s_current;

const node_cfg_t *node_cfg_current(void)
{
    return &s_current;
}

static bool open_nvs(nvs_handle_t *handle, nvs_open_mode_t mode)
{
    esp_err_t err = nvs_open(NVS_NS, mode, handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

void node_cfg_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

bool node_cfg_load(node_cfg_t *out)
{
    memset(out, 0, sizeof(*out));

    nvs_handle_t h;
    if (!open_nvs(&h, NVS_READONLY)) {
        s_current = *out;
        return false;
    }

    uint8_t node_id = 0;
    uint8_t channel = 0;
    uint32_t baud = 0;
    uint8_t fmt = 0;
    size_t mac_len = sizeof(out->bridge_mac);
    esp_err_t e1 = nvs_get_u8(h, "node_id", &node_id);
    esp_err_t e2 = nvs_get_u8(h, "channel", &channel);
    esp_err_t e3 = nvs_get_blob(h, "bridge_mac", out->bridge_mac, &mac_len);
    (void)nvs_get_u32(h, "uart_baud", &baud);
    (void)nvs_get_u8(h, "uart_fmt", &fmt);
    nvs_close(h);

    if (e1 != ESP_OK || e2 != ESP_OK || e3 != ESP_OK || mac_len != 6 ||
        node_id < 1 || node_id > 5 || channel < 1 || channel > 11) {
        s_current = *out;
        return false;
    }

    out->valid = true;
    out->node_id = node_id;
    out->channel = channel;
    out->uart_baud = baud;
    out->uart_fmt = fmt;
    s_current = *out;
    return true;
}

void node_cfg_save(const node_cfg_t *cfg)
{
    nvs_handle_t h;
    if (!open_nvs(&h, NVS_READWRITE)) {
        return;
    }
    esp_err_t err = nvs_set_u8(h, "node_id", cfg->node_id);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, "channel", cfg->channel);
    }
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "bridge_mac", cfg->bridge_mac, 6);
    }
    if (err == ESP_OK && cfg->uart_baud != 0) {
        err = nvs_set_u32(h, "uart_baud", cfg->uart_baud);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(h, "uart_fmt", cfg->uart_fmt);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "save: %s", esp_err_to_name(err));
    } else {
        s_current = *cfg;
    }
    nvs_close(h);
}

void node_cfg_erase(void)
{
    nvs_handle_t h;
    memset(&s_current, 0, sizeof(s_current));
    if (!open_nvs(&h, NVS_READWRITE)) {
        return;
    }
    (void)nvs_erase_all(h);
    (void)nvs_commit(h);
    nvs_close(h);
}
