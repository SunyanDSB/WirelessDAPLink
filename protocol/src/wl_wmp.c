#include "wl_wmp.h"

#include <string.h>

void wl_put_u16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

uint16_t wl_get_u16le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

void wl_put_u32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

uint32_t wl_get_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

uint16_t wl_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

size_t wl_phys_addr_encode(uint8_t *out, size_t cap, const wl_phys_addr_t *addr) {
    if (out == NULL || addr == NULL) {
        return 0;
    }
    if (addr->len == 0 || addr->len > WL_PHYS_ADDR_MAX) {
        return 0;
    }
    if (cap < (size_t)addr->len + 1u) {
        return 0;
    }
    out[0] = addr->len;
    memcpy(out + 1, addr->bytes, addr->len);
    return (size_t)addr->len + 1u;
}

int wl_phys_addr_decode(const uint8_t *buf, size_t len, wl_phys_addr_t *addr) {
    if (buf == NULL || addr == NULL || len < 1u) {
        return -1;
    }
    uint8_t alen = buf[0];
    if (alen == 0 || alen > WL_PHYS_ADDR_MAX || len < (size_t)alen + 1u) {
        return -1;
    }
    memset(addr, 0, sizeof(*addr));
    addr->len = alen;
    memcpy(addr->bytes, buf + 1, alen);
    return 0;
}

size_t wl_frame_encode(uint8_t *out, size_t cap, uint8_t ver, uint8_t type,
                       uint8_t src, uint8_t dst, uint16_t seq,
                       const void *payload, uint16_t payload_len) {
    if (out == NULL || payload_len > WL_WMP_MAX_PAYLOAD) {
        return 0;
    }
    if (payload_len != 0 && payload == NULL) {
        return 0;
    }

    size_t total = (size_t)WL_WMP_HEADER_SIZE + payload_len + WL_WMP_CRC_SIZE;
    if (cap < total) {
        return 0;
    }

    out[0] = WL_WMP_SYNC0;
    out[1] = WL_WMP_SYNC1;
    out[2] = ver;
    out[3] = type;
    out[4] = src;
    out[5] = dst;
    wl_put_u16le(out + 6, seq);
    wl_put_u16le(out + 8, payload_len);
    if (payload_len != 0) {
        memcpy(out + WL_WMP_HEADER_SIZE, payload, payload_len);
    }

    uint16_t crc = wl_crc16(out, (size_t)WL_WMP_HEADER_SIZE + payload_len);
    wl_put_u16le(out + WL_WMP_HEADER_SIZE + payload_len, crc);
    return total;
}

void wl_parser_init(wl_parser_t *p) {
    if (p != NULL) {
        p->len = 0;
    }
}

size_t wl_parser_feed(wl_parser_t *p, const uint8_t *data, size_t len) {
    if (p == NULL || data == NULL || len == 0) {
        return 0;
    }
    if (len > sizeof(p->buf)) {
        data += len - sizeof(p->buf);
        len = sizeof(p->buf);
    }
    if (p->len + len > sizeof(p->buf)) {
        size_t drop = p->len + len - sizeof(p->buf);
        memmove(p->buf, p->buf + drop, p->len - drop);
        p->len -= drop;
    }
    memcpy(p->buf + p->len, data, len);
    p->len += len;
    return len;
}

static void wl_parser_drop_one(wl_parser_t *p) {
    if (p->len == 0) {
        return;
    }
    memmove(p->buf, p->buf + 1, p->len - 1);
    p->len -= 1;
}

int wl_parser_next(wl_parser_t *p, wl_frame_t *out) {
    if (p == NULL || out == NULL) {
        return 0;
    }

    for (;;) {
        size_t sync = 0;
        while (sync + 1u < p->len) {
            if (p->buf[sync] == WL_WMP_SYNC0 && p->buf[sync + 1u] == WL_WMP_SYNC1) {
                break;
            }
            sync++;
        }

        if (sync + 1u >= p->len) {
            /* No complete sync pair. Keep a trailing 0xA5, drop the rest. */
            if (p->len > 0 && p->buf[p->len - 1] == WL_WMP_SYNC0) {
                if (sync > 0) {
                    p->buf[0] = p->buf[p->len - 1];
                }
                p->len = 1;
            } else {
                p->len = 0;
            }
            return 0;
        }

        if (sync > 0) {
            memmove(p->buf, p->buf + sync, p->len - sync);
            p->len -= sync;
        }

        if (p->len < WL_WMP_HEADER_SIZE) {
            return 0;
        }

        uint16_t payload_len = wl_get_u16le(p->buf + 8);
        if (payload_len > WL_WMP_MAX_PAYLOAD) {
            wl_parser_drop_one(p);
            continue;
        }

        size_t total =
            (size_t)WL_WMP_HEADER_SIZE + payload_len + WL_WMP_CRC_SIZE;
        if (p->len < total) {
            return 0;
        }

        uint16_t crc = wl_crc16(p->buf, (size_t)WL_WMP_HEADER_SIZE + payload_len);
        if (crc != wl_get_u16le(p->buf + WL_WMP_HEADER_SIZE + payload_len)) {
            wl_parser_drop_one(p);
            continue;
        }

        out->ver = p->buf[2];
        out->type = p->buf[3];
        out->src = p->buf[4];
        out->dst = p->buf[5];
        out->seq = wl_get_u16le(p->buf + 6);
        out->len = payload_len;
        if (payload_len != 0) {
            memcpy(out->payload, p->buf + WL_WMP_HEADER_SIZE, payload_len);
        }

        memmove(p->buf, p->buf + total, p->len - total);
        p->len -= total;
        return 1;
    }
}

size_t wl_hello_encode(uint8_t *out, size_t cap, const wl_hello_t *hello) {
    if (out == NULL || hello == NULL || cap < WL_HELLO_SIZE) {
        return 0;
    }
    out[0] = hello->proto_ver;
    out[1] = hello->profile_id;
    out[2] = hello->max_nodes;
    out[3] = hello->addr_len;
    wl_put_u16le(out + 4, hello->max_payload);
    wl_put_u16le(out + 6, hello->link_timeout_ms);
    wl_put_u16le(out + 8, hello->status_period_ms);
    wl_put_u32le(out + 10, hello->caps);
    return WL_HELLO_SIZE;
}

int wl_hello_decode(const uint8_t *buf, size_t len, wl_hello_t *hello) {
    if (buf == NULL || hello == NULL || len < WL_HELLO_SIZE) {
        return -1;
    }
    hello->proto_ver = buf[0];
    hello->profile_id = buf[1];
    hello->max_nodes = buf[2];
    hello->addr_len = buf[3];
    hello->max_payload = wl_get_u16le(buf + 4);
    hello->link_timeout_ms = wl_get_u16le(buf + 6);
    hello->status_period_ms = wl_get_u16le(buf + 8);
    hello->caps = wl_get_u32le(buf + 10);
    return 0;
}

size_t wl_tlv_put(uint8_t *out, size_t cap, uint8_t type, const void *value,
                  uint8_t value_len) {
    if (out == NULL || cap < (size_t)value_len + 2u) {
        return 0;
    }
    if (value_len != 0 && value == NULL) {
        return 0;
    }
    out[0] = type;
    out[1] = value_len;
    if (value_len != 0) {
        memcpy(out + 2, value, value_len);
    }
    return (size_t)value_len + 2u;
}

int wl_tlv_next(const uint8_t *buf, size_t len, size_t *offset, uint8_t *type,
                const uint8_t **value, uint8_t *value_len) {
    if (buf == NULL || offset == NULL || *offset > len) {
        return -1;
    }
    size_t off = *offset;
    if (off == len) {
        return 0;
    }
    if (len - off < 2u) {
        return -1;
    }
    uint8_t t = buf[off];
    uint8_t l = buf[off + 1u];
    if (len - off < (size_t)l + 2u) {
        return -1;
    }
    if (type != NULL) {
        *type = t;
    }
    if (value != NULL) {
        *value = buf + off + 2u;
    }
    if (value_len != NULL) {
        *value_len = l;
    }
    *offset = off + 2u + l;
    return 1;
}

int wl_tlv_get(const uint8_t *buf, size_t len, uint8_t type,
               const uint8_t **value, uint8_t *value_len) {
    size_t off = 0;
    uint8_t t = 0;
    const uint8_t *v = NULL;
    uint8_t l = 0;

    while (wl_tlv_next(buf, len, &off, &t, &v, &l) == 1) {
        if (t == type) {
            if (value != NULL) {
                *value = v;
            }
            if (value_len != NULL) {
                *value_len = l;
            }
            return 0;
        }
    }
    return -1;
}
