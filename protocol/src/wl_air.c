#include "wl_air.h"

#include <string.h>

size_t wl_air_encode(uint8_t *out, size_t cap, uint8_t type, const void *payload,
                     uint8_t len) {
    if (out == NULL || len > WL_AIR_MAX_PAYLOAD) {
        return 0;
    }
    if (len != 0 && payload == NULL) {
        return 0;
    }

    size_t total = (size_t)WL_AIR_HEADER_SIZE + len + WL_AIR_CRC_SIZE;
    if (cap < total) {
        return 0;
    }

    out[0] = WL_AIR_SYNC0;
    out[1] = WL_AIR_SYNC1;
    out[2] = WL_AIR_VER;
    out[3] = type;
    out[4] = len;
    if (len != 0) {
        memcpy(out + WL_AIR_HEADER_SIZE, payload, len);
    }

    uint16_t crc = wl_crc16(out, (size_t)WL_AIR_HEADER_SIZE + len);
    wl_put_u16le(out + WL_AIR_HEADER_SIZE + len, crc);
    return total;
}

int wl_air_decode(const uint8_t *buf, size_t len, wl_air_t *out) {
    if (buf == NULL || out == NULL || len < WL_AIR_HEADER_SIZE + WL_AIR_CRC_SIZE) {
        return 0;
    }
    if (buf[0] != WL_AIR_SYNC0 || buf[1] != WL_AIR_SYNC1) {
        return 0;
    }

    uint8_t payload_len = buf[4];
    if (payload_len > WL_AIR_MAX_PAYLOAD) {
        return -1;
    }
    size_t total = (size_t)WL_AIR_HEADER_SIZE + payload_len + WL_AIR_CRC_SIZE;
    if (len < total) {
        return 0;
    }
    uint16_t crc = wl_crc16(buf, (size_t)WL_AIR_HEADER_SIZE + payload_len);
    if (crc != wl_get_u16le(buf + WL_AIR_HEADER_SIZE + payload_len)) {
        return -1;
    }

    out->ver = buf[2];
    out->type = buf[3];
    out->len = payload_len;
    if (payload_len != 0) {
        memcpy(out->payload, buf + WL_AIR_HEADER_SIZE, payload_len);
    }
    return 1;
}

int wl_air_is_wmp(const uint8_t *buf, size_t len) {
    return buf != NULL && len >= 2 && buf[0] == WL_WMP_SYNC0 &&
           buf[1] == WL_WMP_SYNC1;
}
