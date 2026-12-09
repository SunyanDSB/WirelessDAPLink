#include "radio/radio.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "radio/crypto.h"
#include "net/link.h"
#include "net/pair.h"
#include "wl_air.h"

#define TAG "radio"
#define SEND_DONE_BIT BIT0

static EventGroupHandle_t s_send_done;
static uint8_t s_local_mac[6];
static volatile uint32_t s_tx_fail;

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *data,
                    int len)
{
    if (info == NULL || data == NULL || len <= 0) {
        return;
    }
    const uint8_t *mac = info->src_addr;
    uint8_t rssi = info->rx_ctrl ? (uint8_t)(int8_t)info->rx_ctrl->rssi : 0x7F;

    if (wl_air_is_wmp(data, (size_t)len)) {
        link_on_wmp(data, (size_t)len, mac, rssi);
        return;
    }

    wl_air_t air;
    int rc = wl_air_decode(data, (size_t)len, &air);
    if (rc != 1 || air.ver != WL_AIR_VER) {
        ESP_LOGD(TAG, "drop air frame rc=%d", rc);
        return;
    }
    pair_on_air(&air, mac, rssi);
}

static void on_send(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    (void)info;
    if (status != ESP_NOW_SEND_SUCCESS) {
        s_tx_fail++;
        ESP_LOGD(TAG, "send failed");
    }
    if (s_send_done != NULL) {
        xEventGroupSetBits(s_send_done, SEND_DONE_BIT);
    }
}

void node_radio_init(uint8_t channel)
{
    s_send_done = xEventGroupCreate();
    crypto_init();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, s_local_mac));

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_set_pmk(crypto_pmk()));
    ESP_ERROR_CHECK(esp_now_register_recv_cb(on_recv));
    ESP_ERROR_CHECK(esp_now_register_send_cb(on_send));

    const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    (void)radio_add_peer(bcast, NULL, false);

    ESP_LOGI(TAG, "up: mac %02x:%02x:%02x:%02x:%02x:%02x ch %u",
             s_local_mac[0], s_local_mac[1], s_local_mac[2], s_local_mac[3],
             s_local_mac[4], s_local_mac[5], (unsigned)channel);
}

static esp_err_t peer_write(const uint8_t mac[6], const uint8_t *lmk,
                            bool encrypt, bool modify)
{
    esp_now_peer_info_t peer = {0};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;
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
        ESP_LOGW(TAG, "add peer: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

int radio_mod_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt)
{
    esp_err_t err = peer_write(mac, lmk, encrypt, true);
    return err == ESP_OK ? 0 : -1;
}

int radio_del_peer(const uint8_t mac[6])
{
    esp_err_t err = esp_now_del_peer(mac);
    return (err == ESP_OK || err == ESP_ERR_ESPNOW_NOT_FOUND) ? 0 : -1;
}

int radio_send(const uint8_t mac[6], const void *data, size_t len)
{
    if (data == NULL || len == 0 || len > ESP_NOW_MAX_DATA_LEN_V2) {
        return -1;
    }
    return esp_now_send(mac, data, len) == ESP_OK ? 0 : -1;
}

bool radio_wait_send(uint32_t timeout_ms)
{
    if (s_send_done == NULL) {
        return false;
    }
    xEventGroupClearBits(s_send_done, SEND_DONE_BIT);
    EventBits_t bits = xEventGroupWaitBits(s_send_done, SEND_DONE_BIT,
                                           pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(timeout_ms));
    return (bits & SEND_DONE_BIT) != 0;
}

bool radio_last_send_done(void)
{
    if (s_send_done == NULL) {
        return false;
    }
    return (xEventGroupGetBits(s_send_done) & SEND_DONE_BIT) != 0;
}

void radio_local_mac(uint8_t mac[6])
{
    memcpy(mac, s_local_mac, 6);
}

uint8_t radio_channel(void)
{
    uint8_t primary = 0;
    wifi_second_chan_t second;
    if (esp_wifi_get_channel(&primary, &second) != ESP_OK) {
        return 0;
    }
    return primary;
}

int radio_set_channel(uint8_t channel)
{
    return esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) == ESP_OK ? 0
                                                                         : -1;
}

uint32_t radio_tx_fail_count(void)
{
    return s_tx_fail;
}
