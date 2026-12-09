#include "radio/radio.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "radio/crypto.h"
#include "net/discover.h"
#include "net/pair.h"
#include "net/route.h"
#include "wl_air.h"

#define TAG "radio"

#define SEND_DONE_BIT BIT0

static EventGroupHandle_t s_send_done;
static SemaphoreHandle_t s_tx_lock;
static uint8_t s_local_mac[6];

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data,
                    int len)
{
    if (info == NULL || data == NULL || len <= 0) {
        return;
    }
    const uint8_t *mac = info->src_addr;
    uint8_t rssi = info->rx_ctrl ? (uint8_t)(int8_t)info->rx_ctrl->rssi : 0x7F;

    if (wl_air_is_wmp(data, (size_t)len)) {
        route_on_wmp(data, (size_t)len, mac, rssi);
        return;
    }

    wl_air_t air;
    int rc = wl_air_decode(data, (size_t)len, &air);
    if (rc != 1) {
        ESP_LOGD(TAG, "drop air frame rc=%d len=%d", rc, len);
        return;
    }
    if (air.ver != WL_AIR_VER) {
        ESP_LOGD(TAG, "drop air ver %u", (unsigned)air.ver);
        return;
    }

    switch (air.type) {
    case WL_AIR_ANNOUNCE:
        discover_on_announce(mac, rssi, &air);
        break;
    case WL_AIR_PAIR_ACK:
    case WL_AIR_HEARTBEAT:
    case WL_AIR_PAIR_CLEAR:
        pair_on_air(&air, mac, rssi);
        break;
    default:
        ESP_LOGD(TAG, "air type 0x%02X ignored", (unsigned)air.type);
        break;
    }
}

static void on_send(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    (void)info;
    if (status != ESP_NOW_SEND_SUCCESS) {
        ESP_LOGD(TAG, "send failed");
    }
    if (s_send_done != NULL) {
        xEventGroupSetBits(s_send_done, SEND_DONE_BIT);
    }
}

static void add_broadcast_peer(void)
{
    const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, bcast, 6);
    peer.channel = 0;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    esp_err_t err = esp_now_add_peer(&peer);
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGE(TAG, "add broadcast peer: %s", esp_err_to_name(err));
    }
}

void radio_init(void)
{
    s_send_done = xEventGroupCreate();
    s_tx_lock = xSemaphoreCreateMutex();
    crypto_init();

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(CONFIG_WL_RADIO_CHANNEL,
                                         WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, s_local_mac));

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_set_pmk(crypto_pmk()));
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_send));
    add_broadcast_peer();

    ESP_LOGI(TAG, "up: mac %02x:%02x:%02x:%02x:%02x:%02x ch %d",
             s_local_mac[0], s_local_mac[1], s_local_mac[2], s_local_mac[3],
             s_local_mac[4], s_local_mac[5], CONFIG_WL_RADIO_CHANNEL);
}

static esp_err_t peer_write(const uint8_t mac[6], const uint8_t *lmk,
                            bool encrypt, bool modify)
{
    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0; /* follow the current channel */
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = encrypt;
    if (lmk != NULL) {
        memcpy(peer.lmk, lmk, 16);
    }
    esp_err_t err = modify ? esp_now_mod_peer(&peer) : esp_now_add_peer(&peer);
    if (err == ESP_OK) {
        /* Unicast peers run at 24 Mbps (54 Mbps ACK fails at this signal level); broadcast (discovery) keeps the
         * long-range default rate. */
        bool bcast = true;
        for (int i = 0; i < 6; i++) {
            if (mac[i] != 0xFF) {
                bcast = false;
                break;
            }
        }
        if (!bcast) {
            esp_now_rate_config_t rate = {
                .phymode = WIFI_PHY_MODE_11G,
                .rate = WIFI_PHY_RATE_24M,
                .ersu = false,
                .dcm = false,
            };
            esp_err_t rerr = esp_now_set_peer_rate_config(mac, &rate);
            if (rerr != ESP_OK) {
                ESP_LOGW(TAG, "peer rate: %s", esp_err_to_name(rerr));
            }
        }
    }
    return err;
}

int radio_add_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt)
{
    esp_err_t err = peer_write(mac, lmk, encrypt, false);
    if (err == ESP_ERR_ESPNOW_EXIST) {
        err = peer_write(mac, lmk, encrypt, true);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "add peer %02x:%02x:%02x:%02x:%02x:%02x: %s",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                 esp_err_to_name(err));
        return -1;
    }
    return 0;
}

int radio_mod_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt)
{
    esp_err_t err = peer_write(mac, lmk, encrypt, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mod peer: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

int radio_del_peer(const uint8_t mac[6])
{
    esp_err_t err = esp_now_del_peer(mac);
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_NOT_FOUND) {
        ESP_LOGW(TAG, "del peer: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

int radio_send(const uint8_t mac[6], const void *data, size_t len)
{
    if (data == NULL || len == 0 || len > ESP_NOW_MAX_DATA_LEN_V2) {
        return -1;
    }
    esp_err_t err = esp_now_send(mac, data, len);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "send: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

void radio_begin_send(void)
{
    if (s_tx_lock != NULL) {
        (void)xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    }
}

void radio_end_send(void)
{
    if (s_tx_lock != NULL) {
        (void)xSemaphoreGive(s_tx_lock);
    }
}

void radio_prepare_send(void)
{
    if (s_send_done != NULL) {
        xEventGroupClearBits(s_send_done, SEND_DONE_BIT);
    }
}

bool radio_wait_send(uint32_t timeout_ms)
{
    if (s_send_done == NULL) {
        return false;
    }
    EventBits_t bits = xEventGroupWaitBits(s_send_done, SEND_DONE_BIT,
                                           pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_ms));
    return (bits & SEND_DONE_BIT) != 0;
}

int radio_send_wait(const uint8_t mac[6], const void *data, size_t len,
                    uint32_t timeout_ms)
{
    if (data == NULL || len == 0 || len > ESP_NOW_MAX_DATA_LEN_V2) {
        return -1;
    }

    TickType_t start = xTaskGetTickCount();
    TickType_t limit = pdMS_TO_TICKS(timeout_ms);

    for (;;) {
        esp_err_t err = esp_now_send(mac, data, len);
        if (err == ESP_OK) {
            return 0;
        }
        if (err != ESP_ERR_ESPNOW_NO_MEM) {
            ESP_LOGW(TAG, "send: %s", esp_err_to_name(err));
            return -1;
        }
        if ((xTaskGetTickCount() - start) >= limit) {
            return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

void radio_local_mac(uint8_t mac[6])
{
    memcpy(mac, s_local_mac, 6);
}

uint8_t radio_channel(void)
{
    return (uint8_t)CONFIG_WL_RADIO_CHANNEL;
}
