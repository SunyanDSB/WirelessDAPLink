#include "store/bind_store.h"

#include <string.h>

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/flash.h"
#include "pico/platform.h"

#include "log/wl_log.h"

#define SLOT_SIZE 4096u
#define SLOT_BASE (PICO_FLASH_SIZE_BYTES - 2u * SLOT_SIZE)
#define HEADER_SIZE 16u
#define ENTRY_SIZE 24u
#define MAGIC 0x4E424C57u /* "WLBN" */
#define VERSION 1u
#define SAFE_TIMEOUT_MS 500u

static bind_entry_t s_entries[WL_BIND_SLOT_COUNT];
static bool s_used[WL_BIND_SLOT_COUNT];
static uint32_t s_sequences[2];

static uint8_t s_image[SLOT_SIZE];

static uint32_t slot_offset(unsigned slot)
{
    return SLOT_BASE + slot * SLOT_SIZE;
}

static void entry_to_bytes(uint8_t *p, const bind_entry_t *e)
{
    p[0] = e->channel;
    p[1] = e->node_id;
    p[2] = e->addr_len;
    memset(p + 3, 0, WL_PHYS_ADDR_MAX);
    memcpy(p + 3, e->addr, e->addr_len > WL_PHYS_ADDR_MAX ? WL_PHYS_ADDR_MAX
                                                          : e->addr_len);
    p[19] = e->profile_id;
    p[20] = e->flags;
    p[21] = 0;
    p[22] = 0;
    p[23] = 0;
}

static void bytes_to_entry(const uint8_t *p, bind_entry_t *e)
{
    memset(e, 0, sizeof(*e));
    e->channel = p[0];
    e->node_id = p[1];
    e->addr_len = p[2];
    if (e->addr_len > WL_PHYS_ADDR_MAX) {
        e->addr_len = WL_PHYS_ADDR_MAX;
    }
    memcpy(e->addr, p + 3, e->addr_len);
    e->profile_id = p[19];
    e->flags = p[20];
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Load one slot into s_entries if it is valid and newer. */
static bool load_slot(unsigned slot, bool *newer)
{
    const uint8_t *flash = (const uint8_t *)(XIP_BASE + slot_offset(slot));
    uint32_t magic = rd32(flash);
    uint16_t length = rd16(flash + 8);
    uint16_t version = rd16(flash + 10);
    uint16_t crc = rd16(flash + 12);

    s_sequences[slot] = 0; /* erased/invalid slots must not poison the sequence */
    *newer = false;

    if (magic != MAGIC || version != VERSION || length > 120u ||
        length % ENTRY_SIZE != 0) {
        return false;
    }
    if (wl_crc16(flash + HEADER_SIZE, length) != crc) {
        return false;
    }

    s_sequences[slot] = rd32(flash + 4);

    size_t count = length / ENTRY_SIZE;
    memset(s_used, 0, sizeof(s_used));
    memset(s_entries, 0, sizeof(s_entries));
    for (size_t i = 0; i < count && i < WL_BIND_SLOT_COUNT; i++) {
        bytes_to_entry(flash + HEADER_SIZE + i * ENTRY_SIZE, &s_entries[i]);
        s_used[i] = s_entries[i].channel >= WL_CHANNEL_MIN &&
                    s_entries[i].channel <= WL_CHANNEL_MAX;
    }
    *newer = true;
    return true;
}

void bind_store_init(void)
{
    memset(s_used, 0, sizeof(s_used));
    memset(s_entries, 0, sizeof(s_entries));
    s_sequences[0] = 0;
    s_sequences[1] = 0;

    bool ok0, ok1, newer = false;
    ok0 = load_slot(0, &newer);
    uint32_t seq0 = s_sequences[0];
    ok1 = load_slot(1, &newer);
    uint32_t seq1 = s_sequences[1];

    if (!ok0 && !ok1) {
        memset(s_used, 0, sizeof(s_used));
        memset(s_entries, 0, sizeof(s_entries));
        WL_LOGI("store", "binding table empty");
        return;
    }
    if (ok0 && ok1 && seq0 >= seq1) {
        (void)load_slot(0, &newer);
    } else if (ok0 && !ok1) {
        (void)load_slot(0, &newer);
    } else if (ok1) {
        (void)load_slot(1, &newer);
    }

    WL_LOGI("store", "binding table loaded: %u entries, seq %lu",
            (unsigned)bind_store_count(),
            (unsigned long)(ok0 && ok1 ? (seq0 > seq1 ? seq0 : seq1)
                                       : (ok0 ? seq0 : seq1)));
}

static int find_channel(uint8_t channel)
{
    for (size_t i = 0; i < WL_BIND_SLOT_COUNT; i++) {
        if (s_used[i] && s_entries[i].channel == channel) {
            return (int)i;
        }
    }
    return -1;
}

static int free_slot(void)
{
    for (size_t i = 0; i < WL_BIND_SLOT_COUNT; i++) {
        if (!s_used[i]) {
            return (int)i;
        }
    }
    return -1;
}

bool bind_store_get(uint8_t channel, bind_entry_t *out)
{
    int i = find_channel(channel);
    if (i < 0 || out == NULL) {
        return false;
    }
    *out = s_entries[i];
    return true;
}

uint8_t bind_store_count(void)
{
    uint8_t n = 0;
    for (size_t i = 0; i < WL_BIND_SLOT_COUNT; i++) {
        if (s_used[i]) {
            n++;
        }
    }
    return n;
}

bool bind_store_next(uint8_t *cursor, bind_entry_t *out)
{
    if (cursor == NULL || out == NULL) {
        return false;
    }
    for (uint8_t ch = (uint8_t)(*cursor + 1u); ch <= WL_CHANNEL_MAX; ch++) {
        int i = find_channel(ch);
        if (i >= 0) {
            *cursor = ch;
            *out = s_entries[i];
            return true;
        }
    }
    return false;
}

typedef struct {
    uint32_t offset;
    const uint8_t *data;
    uint32_t len;
} flash_job_t;

static void flash_program_cb(void *param)
{
    flash_job_t *job = (flash_job_t *)param;
    flash_range_erase(job->offset, SLOT_SIZE);
    flash_range_program(job->offset, job->data, job->len);
}

static bool write_slots(void)
{
    /* Serialize the table. */
    memset(s_image, 0, sizeof(s_image));
    size_t count = 0;
    for (size_t i = 0; i < WL_BIND_SLOT_COUNT; i++) {
        if (s_used[i]) {
            entry_to_bytes(s_image + HEADER_SIZE + count * ENTRY_SIZE,
                           &s_entries[i]);
            count++;
        }
    }
    uint16_t length = (uint16_t)(count * ENTRY_SIZE);
    uint32_t max_seq = s_sequences[0] > s_sequences[1] ? s_sequences[0]
                                                       : s_sequences[1];
    uint32_t seq = max_seq + 1u;

    wr32(s_image, MAGIC);
    wr32(s_image + 4, seq);
    wr16(s_image + 8, length);
    wr16(s_image + 10, VERSION);
    wr16(s_image + 12, wl_crc16(s_image + HEADER_SIZE, length));

    /* Write the slot that does not hold the newest valid table. */
    unsigned target = s_sequences[0] <= s_sequences[1] ? 0u : 1u;
    uint32_t off = slot_offset(target);

    flash_job_t job = {
        .offset = off,
        .data = s_image,
        .len = HEADER_SIZE + length,
    };
    int rc = flash_safe_execute(flash_program_cb, &job, SAFE_TIMEOUT_MS);
    if (rc != 0) {
        WL_LOGE("store", "flash write failed rc=%d", rc);
        return false;
    }

    const uint8_t *check = (const uint8_t *)(XIP_BASE + off);
    if (memcmp(check, s_image, job.len) != 0) {
        WL_LOGE("store", "readback mismatch");
        return false;
    }

    s_sequences[target] = seq;
    WL_LOGI("store", "saved %u entries seq %lu to slot %u", (unsigned)count,
            (unsigned long)seq, target);
    return true;
}

bool bind_store_set(uint8_t channel, uint8_t node_id, const uint8_t *addr,
                    uint8_t addr_len)
{
    if (channel < WL_CHANNEL_MIN || channel > WL_CHANNEL_MAX || addr == NULL ||
        addr_len == 0 || addr_len > WL_PHYS_ADDR_MAX) {
        return false;
    }

    int i = find_channel(channel);
    if (i < 0) {
        i = free_slot();
        if (i < 0) {
            WL_LOGW("store", "no free entry");
            return false;
        }
    }

    bind_entry_t e = {0};
    e.channel = channel;
    e.node_id = node_id;
    e.addr_len = addr_len;
    memcpy(e.addr, addr, addr_len);
    e.profile_id = WL_PROFILE_ESPNOW_2G4;

    if (s_used[i] && memcmp(&s_entries[i], &e, sizeof(e)) == 0) {
        return true; /* unchanged */
    }
    s_entries[i] = e;
    s_used[i] = true;
    return write_slots();
}

bool bind_store_clear(uint8_t channel)
{
    int i = find_channel(channel);
    if (i < 0) {
        return true;
    }
    memset(&s_entries[i], 0, sizeof(s_entries[i]));
    s_used[i] = false;
    return write_slots();
}
