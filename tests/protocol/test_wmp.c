#include <stdio.h>
#include <string.h>

#include "wl_protocol.h"

static int g_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static void test_crc(void) {
    static const uint8_t vector[] = "123456789";
    CHECK(wl_crc16(vector, sizeof(vector) - 1) == 0x29B1u);
    CHECK(wl_crc16(NULL, 0) == 0xFFFFu);
}

static void test_le_helpers(void) {
    uint8_t b[4];

    wl_put_u16le(b, 0x1234u);
    CHECK(b[0] == 0x34u && b[1] == 0x12u);
    CHECK(wl_get_u16le(b) == 0x1234u);

    wl_put_u32le(b, 0x89ABCDEFu);
    CHECK(b[0] == 0xEFu && b[1] == 0xCDu && b[2] == 0xABu && b[3] == 0x89u);
    CHECK(wl_get_u32le(b) == 0x89ABCDEFu);
}

static void test_encode_roundtrip(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    static const char msg[] = "hello";
    wl_parser_t parser;
    wl_frame_t frame;

    size_t n = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_SERIAL_DOWN,
                               WL_ADDR_HOST, WL_ADDR_NODE(1), 0x1234u, msg, 5);
    CHECK(n == (size_t)WL_WMP_HEADER_SIZE + 5u + WL_WMP_CRC_SIZE);
    CHECK(buf[0] == WL_WMP_SYNC0 && buf[1] == WL_WMP_SYNC1);
    CHECK(buf[2] == WL_WMP_VER && buf[3] == WL_TYPE_SERIAL_DOWN);
    CHECK(buf[4] == WL_ADDR_HOST && buf[5] == WL_ADDR_NODE(1));
    CHECK(wl_get_u16le(buf + 6) == 0x1234u);
    CHECK(wl_get_u16le(buf + 8) == 5u);

    wl_parser_init(&parser);
    CHECK(wl_parser_feed(&parser, buf, n) == n);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.ver == WL_WMP_VER);
    CHECK(frame.type == WL_TYPE_SERIAL_DOWN);
    CHECK(frame.src == WL_ADDR_HOST);
    CHECK(frame.dst == WL_ADDR_NODE(1));
    CHECK(frame.seq == 0x1234u);
    CHECK(frame.len == 5u);
    CHECK(memcmp(frame.payload, msg, 5) == 0);
    CHECK(wl_parser_next(&parser, &frame) == 0);
}

static void test_byte_by_byte(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    wl_parser_t parser;
    wl_frame_t frame;
    int frames = 0;

    size_t n = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_HEARTBEAT,
                               WL_ADDR_MODULE, WL_ADDR_HOST, 7u, NULL, 0);
    CHECK(n == (size_t)WL_WMP_HEADER_SIZE + WL_WMP_CRC_SIZE);

    wl_parser_init(&parser);
    for (size_t i = 0; i < n; i++) {
        wl_parser_feed(&parser, &buf[i], 1);
        if (wl_parser_next(&parser, &frame) == 1) {
            frames++;
        }
    }
    CHECK(frames == 1);
    CHECK(frame.type == WL_TYPE_HEARTBEAT);
    CHECK(frame.len == 0u);
}

static void test_split_feed(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    wl_parser_t parser;
    wl_frame_t frame;

    size_t n = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_DISCOVER_REQ,
                               WL_ADDR_HOST, WL_ADDR_MODULE, 1u, "abc", 3);
    wl_parser_init(&parser);
    CHECK(wl_parser_feed(&parser, buf, n / 2) == n / 2);
    CHECK(wl_parser_next(&parser, &frame) == 0);
    CHECK(wl_parser_feed(&parser, buf + n / 2, n - n / 2) == n - n / 2);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_DISCOVER_REQ);
    CHECK(frame.len == 3u);
    CHECK(memcmp(frame.payload, "abc", 3) == 0);
}

static void test_two_frames_in_one_feed(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    wl_parser_t parser;
    wl_frame_t frame;

    size_t n1 = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_SERIAL_DOWN,
                                WL_ADDR_HOST, WL_ADDR_NODE(1), 1u, "one", 3);
    size_t n2 = wl_frame_encode(buf + n1, sizeof(buf) - n1, WL_WMP_VER,
                                WL_TYPE_SERIAL_UP, WL_ADDR_NODE(2), WL_ADDR_HOST,
                                2u, "two", 3);
    CHECK(n1 > 0 && n2 > 0);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, buf, n1 + n2);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_SERIAL_DOWN && frame.seq == 1u);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_SERIAL_UP && frame.seq == 2u);
    CHECK(wl_parser_next(&parser, &frame) == 0);
}

static void test_bad_crc_resync(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    wl_parser_t parser;
    wl_frame_t frame;

    size_t n1 = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_SERIAL_DOWN,
                                WL_ADDR_HOST, WL_ADDR_NODE(1), 1u, "bad", 3);
    buf[n1 - 1u] ^= 0xFFu; /* break the CRC */
    size_t n2 = wl_frame_encode(buf + n1, sizeof(buf) - n1, WL_WMP_VER,
                                WL_TYPE_SERIAL_UP, WL_ADDR_NODE(1), WL_ADDR_HOST,
                                2u, "ok", 2);
    CHECK(n1 > 0 && n2 > 0);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, buf, n1 + n2);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_SERIAL_UP);
    CHECK(frame.seq == 2u);
    CHECK(frame.len == 2u);
    CHECK(memcmp(frame.payload, "ok", 2) == 0);
}

static void test_garbage_prefix(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    const uint8_t garbage[3] = {0x00u, 0x11u, 0x22u};
    wl_parser_t parser;
    wl_frame_t frame;

    size_t n = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_HEARTBEAT,
                               WL_ADDR_MODULE, WL_ADDR_HOST, 3u, NULL, 0);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, garbage, sizeof(garbage));
    wl_parser_feed(&parser, buf, n);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_HEARTBEAT);
}

static void test_oversized_len(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];
    const uint8_t bad[10] = {WL_WMP_SYNC0, WL_WMP_SYNC1, WL_WMP_VER, WL_TYPE_LOG,
                             WL_ADDR_MODULE, WL_ADDR_HOST, 0x00u, 0x00u, 0xFFu,
                             0xFFu};
    wl_parser_t parser;
    wl_frame_t frame;

    size_t n = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_HEARTBEAT,
                               WL_ADDR_MODULE, WL_ADDR_HOST, 4u, NULL, 0);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, bad, sizeof(bad));
    wl_parser_feed(&parser, buf, n);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_HEARTBEAT);
    CHECK(frame.seq == 4u);
}

static void test_max_payload(void) {
    uint8_t payload[WL_WMP_MAX_PAYLOAD];
    uint8_t buf[WL_WMP_MAX_FRAME];
    wl_parser_t parser;
    wl_frame_t frame;

    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)i;
    }

    size_t n = wl_frame_encode(buf, sizeof(buf), WL_WMP_VER, WL_TYPE_SERIAL_DOWN,
                               WL_ADDR_HOST, WL_ADDR_NODE(5), 9u, payload,
                               (uint16_t)sizeof(payload));
    CHECK(n == WL_WMP_MAX_FRAME);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, buf, n);
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.len == WL_WMP_MAX_PAYLOAD);
    CHECK(memcmp(frame.payload, payload, sizeof(payload)) == 0);
}

static void test_encode_rejects_bad_args(void) {
    uint8_t buf[WL_WMP_MAX_FRAME];

    CHECK(wl_frame_encode(NULL, sizeof(buf), 1, 1, 0, 0, 0, NULL, 0) == 0);
    CHECK(wl_frame_encode(buf, sizeof(buf), 1, 1, 0, 0, 0, NULL, 1) == 0);
    CHECK(wl_frame_encode(buf, WL_WMP_MAX_FRAME - 1u, 1, 1, 0, 0, 0,
                          "x", WL_WMP_MAX_PAYLOAD) == 0);
}

static void test_phys_addr(void) {
    uint8_t buf[WL_PHYS_ADDR_MAX + 1u];
    wl_phys_addr_t addr;
    wl_phys_addr_t out;

    memset(&addr, 0, sizeof(addr));
    addr.len = 6;
    for (uint8_t i = 0; i < 6; i++) {
        addr.bytes[i] = (uint8_t)(0x10u + i);
    }
    CHECK(wl_phys_addr_encode(buf, sizeof(buf), &addr) == 7u);
    CHECK(buf[0] == 6u);
    CHECK(wl_phys_addr_decode(buf, 7, &out) == 0);
    CHECK(out.len == 6u);
    CHECK(memcmp(out.bytes, addr.bytes, 6) == 0);

    addr.len = WL_PHYS_ADDR_MAX;
    for (uint8_t i = 0; i < WL_PHYS_ADDR_MAX; i++) {
        addr.bytes[i] = i;
    }
    CHECK(wl_phys_addr_encode(buf, sizeof(buf), &addr) == WL_PHYS_ADDR_MAX + 1u);
    CHECK(wl_phys_addr_decode(buf, sizeof(buf), &out) == 0);
    CHECK(out.len == WL_PHYS_ADDR_MAX);
    CHECK(memcmp(out.bytes, addr.bytes, WL_PHYS_ADDR_MAX) == 0);

    addr.len = 0;
    CHECK(wl_phys_addr_encode(buf, sizeof(buf), &addr) == 0);
    CHECK(wl_phys_addr_decode((const uint8_t *)"\x00", 1, &out) == -1);

    addr.len = WL_PHYS_ADDR_MAX + 1u;
    CHECK(wl_phys_addr_encode(buf, sizeof(buf), &addr) == 0);
    CHECK(wl_phys_addr_decode((const uint8_t *)"\x06\x01", 2, &out) == -1);
}

static void test_node_addr(void) {
    CHECK(WL_ADDR_NODE(1) == 0x11u);
    CHECK(WL_ADDR_NODE(5) == 0x15u);
    CHECK(WL_ADDR_NODE_ID(0x15u) == 5u);
    CHECK(WL_ADDR_NODE(WL_NODE_ID_MAX) == 0x15u);
}

static void test_hello(void) {
    uint8_t buf[WL_HELLO_SIZE];
    wl_hello_t hello;
    wl_hello_t out;

    hello.proto_ver = WL_PROTO_VER;
    hello.profile_id = WL_PROFILE_ESPNOW_2G4;
    hello.max_nodes = 5;
    hello.addr_len = 6;
    hello.max_payload = 1024;
    hello.link_timeout_ms = 1500;
    hello.status_period_ms = 1000;
    hello.caps = WL_CAP_BROADCAST | WL_CAP_ENCRYPT | WL_CAP_RSSI | WL_CAP_LINK_EVENT;

    CHECK(wl_hello_encode(buf, sizeof(buf), &hello) == WL_HELLO_SIZE);
    CHECK(buf[0] == WL_PROTO_VER);
    CHECK(wl_get_u32le(buf + 10) == hello.caps);
    CHECK(wl_hello_decode(buf, sizeof(buf), &out) == 0);
    CHECK(out.proto_ver == hello.proto_ver);
    CHECK(out.profile_id == hello.profile_id);
    CHECK(out.max_nodes == hello.max_nodes);
    CHECK(out.addr_len == hello.addr_len);
    CHECK(out.max_payload == hello.max_payload);
    CHECK(out.link_timeout_ms == hello.link_timeout_ms);
    CHECK(out.status_period_ms == hello.status_period_ms);
    CHECK(out.caps == hello.caps);

    CHECK(wl_hello_decode(buf, WL_HELLO_SIZE - 1u, &out) == -1);
    CHECK(wl_hello_encode(buf, WL_HELLO_SIZE - 1u, &hello) == 0);
}

static void test_tlv(void) {
    uint8_t buf[32];
    static const uint8_t v1[] = {'a', 'b', 'c'};
    const uint8_t v2[] = {0x34u, 0x12u};
    const uint8_t *value = NULL;
    uint8_t value_len = 0;
    size_t off = 0;
    uint8_t type = 0;
    size_t n = 0;
    int count = 0;

    n += wl_tlv_put(buf + n, sizeof(buf) - n, 1, v1, 3);
    n += wl_tlv_put(buf + n, sizeof(buf) - n, 2, v2, 2);
    CHECK(n == 9u);

    while (wl_tlv_next(buf, n, &off, &type, &value, &value_len) == 1) {
        if (count == 0) {
            CHECK(type == 1u && value_len == 3u && memcmp(value, v1, 3) == 0);
        } else if (count == 1) {
            CHECK(type == 2u && value_len == 2u && memcmp(value, v2, 2) == 0);
        }
        count++;
    }
    CHECK(count == 2);

    CHECK(wl_tlv_get(buf, n, 2, &value, &value_len) == 0);
    CHECK(value_len == 2u && value[0] == 0x34u && value[1] == 0x12u);
    CHECK(wl_tlv_get(buf, n, 9, &value, &value_len) == -1);

    /* Zero-length TLV. */
    CHECK(wl_tlv_put(buf, sizeof(buf), 3, NULL, 0) == 2u);
    CHECK(wl_tlv_get(buf, 2, 3, &value, &value_len) == 0);
    CHECK(value_len == 0u);

    /* Malformed: declared length runs past the buffer. */
    buf[0] = 1u;
    buf[1] = 5u;
    buf[2] = 0u;
    off = 0;
    CHECK(wl_tlv_next(buf, 3, &off, &type, &value, &value_len) == -1);
}

static int cfg_crc_ok(const uint8_t *buf, size_t len) {
    if (len < 8u || buf[0] != 0xAAu || buf[1] != 0x55u) {
        return 0;
    }
    size_t data_len = ((size_t)buf[4] << 8) | (size_t)buf[5];
    size_t body = 6u + data_len;
    if (len != body + 2u) {
        return 0;
    }
    uint16_t crc = wl_crc16(buf, body);
    uint16_t wire = (uint16_t)(((uint16_t)buf[body] << 8) | (uint16_t)buf[body + 1u]);
    return crc == wire;
}

/* Exact frames from docs/frame-protocol.md section 8. */
static void test_doc_vectors(void) {
    static const uint8_t hello[] = {
        0xA5, 0x5A, 0x01, 0x01, 0x01, 0x00, 0x01, 0x00, 0x0E, 0x00,
        0x01, 0x01, 0x05, 0x06, 0x00, 0x04, 0xDC, 0x05, 0xE8, 0x03,
        0x27, 0x00, 0x00, 0x00, 0x6E, 0x24,
    };
    static const uint8_t serial_down[] = {
        0xA5, 0x5A, 0x01, 0x10, 0x00, 0x11, 0x34, 0x12, 0x05, 0x00,
        0x68, 0x65, 0x6C, 0x6C, 0x6F, 0xB0, 0xAB,
    };
    static const uint8_t radio_cfg[] = {
        0xA5, 0x5A, 0x01, 0x07, 0x00, 0x01, 0x03, 0x00, 0x06, 0x00,
        0x01, 0x01, 0x06, 0x02, 0x01, 0x01, 0xBA, 0xDF,
    };
    static const uint8_t dap_data[] = {
        0xA5, 0x5A, 0x01, 0x20, 0x00, 0x11, 0x02, 0x00, 0x05, 0x00,
        0x01, 0x00, 0x00, 0x02, 0x00, 0x89, 0xE1,
    };
    static const uint8_t cfg_get_info[] = {
        0xAA, 0x55, 0x01, 0x00, 0x00, 0x00, 0x29, 0xEB,
    };
    static const uint8_t cfg_ack[] = {
        0xAA, 0x55, 0x80, 0x00, 0x00, 0x02, 0x00, 0x01, 0x1F, 0xFA,
    };
    static const uint8_t cfg_info_rsp[] = {
        0xAA, 0x55, 0x81, 0x00, 0x00, 0x0A, 0x01, 0x00, 0x01, 0x00,
        0x05, 0x00, 0x00, 0x05, 0x00, 0x00, 0x8A, 0x0B,
    };

    wl_parser_t parser;
    wl_frame_t frame;
    wl_hello_t hello_dec;
    const uint8_t *value = NULL;
    uint8_t value_len = 0;

    wl_parser_init(&parser);
    CHECK(wl_parser_feed(&parser, hello, sizeof(hello)) == sizeof(hello));
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.ver == 1u && frame.type == WL_TYPE_HELLO);
    CHECK(frame.src == WL_ADDR_MODULE && frame.dst == WL_ADDR_HOST);
    CHECK(frame.seq == 1u && frame.len == WL_HELLO_SIZE);
    CHECK(wl_hello_decode(frame.payload, frame.len, &hello_dec) == 0);
    CHECK(hello_dec.profile_id == WL_PROFILE_ESPNOW_2G4);
    CHECK(hello_dec.max_nodes == 5u && hello_dec.addr_len == 6u);
    CHECK(hello_dec.max_payload == 1024u);
    CHECK(hello_dec.link_timeout_ms == 1500u);
    CHECK(hello_dec.status_period_ms == 1000u);
    CHECK(hello_dec.caps == (WL_CAP_BROADCAST | WL_CAP_ENCRYPT | WL_CAP_RSSI |
                             WL_CAP_LINK_EVENT));

    wl_parser_init(&parser);
    wl_parser_feed(&parser, serial_down, sizeof(serial_down));
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_SERIAL_DOWN && frame.src == WL_ADDR_HOST);
    CHECK(frame.dst == WL_ADDR_NODE(1) && frame.seq == 0x1234u);
    CHECK(frame.len == 5u && memcmp(frame.payload, "hello", 5) == 0);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, radio_cfg, sizeof(radio_cfg));
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_RADIO_CFG && frame.len == 6u);
    CHECK(wl_tlv_get(frame.payload, frame.len, 0x01u, &value, &value_len) == 0);
    CHECK(value_len == 1u && value[0] == 6u);
    CHECK(wl_tlv_get(frame.payload, frame.len, 0x02u, &value, &value_len) == 0);
    CHECK(value_len == 1u && value[0] == 1u);

    wl_parser_init(&parser);
    wl_parser_feed(&parser, dap_data, sizeof(dap_data));
    CHECK(wl_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == WL_TYPE_DAP_DATA && frame.len == 5u);
    CHECK(frame.payload[0] == 1u && frame.payload[1] == 0u && frame.payload[2] == 0u);
    CHECK(frame.payload[3] == 0x02u && frame.payload[4] == 0x00u);

    CHECK(cfg_crc_ok(cfg_get_info, sizeof(cfg_get_info)));
    CHECK(cfg_get_info[2] == 0x01u && cfg_get_info[3] == 0x00u);
    CHECK(cfg_crc_ok(cfg_ack, sizeof(cfg_ack)));
    CHECK(cfg_ack[2] == 0x80u && cfg_ack[6] == 0x00u && cfg_ack[7] == 0x01u);
    CHECK(cfg_crc_ok(cfg_info_rsp, sizeof(cfg_info_rsp)));
    CHECK(cfg_info_rsp[2] == 0x81u && cfg_info_rsp[5] == 0x0Au);
}

int main(void) {
    test_crc();
    test_le_helpers();
    test_encode_roundtrip();
    test_byte_by_byte();
    test_split_feed();
    test_two_frames_in_one_feed();
    test_bad_crc_resync();
    test_garbage_prefix();
    test_oversized_len();
    test_max_payload();
    test_encode_rejects_bad_args();
    test_phys_addr();
    test_node_addr();
    test_hello();
    test_tlv();
    test_doc_vectors();

    if (g_failures != 0) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all protocol tests passed\n");
    return 0;
}
