#include "net/discover.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "net/route.h"
#include "link/wmp.h"
#include "wl_types.h"

#define TAG "disc"

#define DISC_MAX 16u
#define DISC_TTL_MS 3000u

typedef struct {
    bool used;
    uint8_t mac[6];
    uint8_t rssi;
    uint8_t model;
    uint16_t fw_ver;
    uint32_t last_seen_ms;
} disc_entry_t;

static disc_entry_t s_entries[DISC_MAX];

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void discover_init(void)
{
    memset(s_entries, 0, sizeof(s_entries));
}

void discover_on_announce(const uint8_t mac[6], uint8_t rssi,
                          const wl_air_t *air)
{
    if (air == NULL || air->len < WL_AIR_ANNOUNCE_LEN) {
        return;
    }

    uint32_t now = now_ms();
    disc_entry_t *slot = NULL;
    for (size_t i = 0; i < DISC_MAX; i++) {
        if (s_entries[i].used && memcmp(s_entries[i].mac, mac, 6) == 0) {
            slot = &s_entries[i];
            break;
        }
        if (!s_entries[i].used && slot == NULL) {
            slot = &s_entries[i];
        }
    }
    if (slot == NULL) {
        /* Full: replace the oldest entry. */
        slot = &s_entries[0];
        for (size_t i = 1; i < DISC_MAX; i++) {
            if (s_entries[i].last_seen_ms < slot->last_seen_ms) {
                slot = &s_entries[i];
            }
        }
    }

    slot->used = true;
    memcpy(slot->mac, mac, 6);
    slot->rssi = rssi;
    slot->model = air->payload[1];
    slot->fw_ver = (uint16_t)(air->payload[2] | (air->payload[3] << 8));
    slot->last_seen_ms = now;
}

void discover_reply(void)
{
    uint32_t now = now_ms();

    /* Collect fresh entries first so the last one can carry the last flag. */
    struct {
        const disc_entry_t *entry;
        bool bound;
    } fresh[DISC_MAX];
    size_t count = 0;

    for (size_t i = 0; i < DISC_MAX; i++) {
        if (!s_entries[i].used) {
            continue;
        }
        if ((uint32_t)(now - s_entries[i].last_seen_ms) > DISC_TTL_MS) {
            s_entries[i].used = false;
            continue;
        }
        fresh[count].entry = &s_entries[i];
        fresh[count].bound = route_by_mac(s_entries[i].mac) != NULL;
        count++;
    }

    for (size_t i = 0; i < count; i++) {
        uint8_t payload[1 + 6 + 1 + 1 + 1];
        size_t off = 0;
        payload[off++] = 6;
        memcpy(payload + off, fresh[i].entry->mac, 6);
        off += 6;
        payload[off++] = fresh[i].entry->rssi;
        payload[off++] = (uint8_t)((fresh[i].bound ? 0x01u : 0u) |
                                   (i + 1 == count ? 0x02u : 0u));
        payload[off++] = 0; /* name_len */

        if (!wmp_send(WL_TYPE_DISCOVER_RPT, WL_ADDR_HOST, payload,
                      (uint16_t)off)) {
            ESP_LOGW(TAG, "host queue full at %u/%u", (unsigned)(i + 1),
                     (unsigned)count);
            return;
        }
    }

    ESP_LOGI(TAG, "scan reply: %u node(s)", (unsigned)count);
}
