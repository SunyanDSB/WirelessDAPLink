/*
 * DAP sub-protocol checks: field layout, Ctl actions and 8-bit serial
 * arithmetic used by dedupe and cumulative ACK.
 */

#include <stdio.h>
#include <string.h>

#include "wl_dap.h"
#include "wl_wmp.h"

static int g_failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static void test_layout(void) {
    CHECK(WL_DAP_OFF_SESSION == 0u && WL_DAP_OFF_SUBSEQ == 1u);
    CHECK(WL_DAP_OFF_FLAGS == 2u && WL_DAP_OFF_PACKET == 3u);
    CHECK(WL_DAP_DATA_HDR_SIZE == 3u);
    CHECK(WL_DAP_OFF_ACK_SEQ == 1u && WL_DAP_ACK_SIZE == 2u);
    CHECK(WL_DAP_OFF_CTL_ACTION == 0u && WL_DAP_OFF_CTL_REASON == 1u);
    CHECK(WL_DAP_CTL_SIZE == 2u);

    CHECK(WL_DAP_FLAG_FIRST == 0x01u && WL_DAP_FLAG_LAST == 0x02u);
    CHECK(WL_DAP_PACKET_MAX == 64u);
    CHECK(WL_DAP_DATA_MAX == 67u);
    CHECK(WL_DAP_DATA_MAX <= WL_WMP_MAX_PAYLOAD);
}

static void test_enum_values(void) {
    /* Values are wire constants; keep them stable. */
    CHECK(WL_DAP_CTL_START == 0 && WL_DAP_CTL_STOP == 1);
    CHECK(WL_DAP_CTL_START_ACK == 2 && WL_DAP_CTL_START_FAIL == 3);
    CHECK(WL_DAP_CTL_STOP_ACK == 4);

    CHECK(WL_MODE_NORMAL == 0 && WL_MODE_PAUSE == 1 && WL_MODE_DAP == 2);

    CHECK(WL_DAP_WINDOW_DEPTH == 1u);
    CHECK(WL_DAP_TIMEOUT_MS == 10u);
    CHECK(WL_DAP_MAX_RETRIES == 3u);
    CHECK(WL_DAP_IDLE_TIMEOUT_MS == 30000u);
}

static void test_seq_next(void) {
    CHECK(wl_dap_seq_next(0u) == 1u);
    CHECK(wl_dap_seq_next(41u) == 42u);
    CHECK(wl_dap_seq_next(254u) == 255u);
    CHECK(wl_dap_seq_next(255u) == 0u);
}

static void test_seq_after(void) {
    CHECK(wl_dap_seq_after(1u, 0u));
    CHECK(wl_dap_seq_after(42u, 41u));
    CHECK(wl_dap_seq_after(255u, 254u));
    CHECK(wl_dap_seq_after(0u, 255u)); /* wrap */
    CHECK(wl_dap_seq_after(127u, 0u)); /* largest forward distance */

    CHECK(!wl_dap_seq_after(0u, 0u));   /* equal */
    CHECK(!wl_dap_seq_after(0u, 1u));   /* behind */
    CHECK(!wl_dap_seq_after(254u, 255u));
    CHECK(!wl_dap_seq_after(0u, 128u)); /* half-range is ambiguous */
    CHECK(!wl_dap_seq_after(128u, 0u));
}

/* The doc vector for DAP_DATA is 01 00 00 02 00: session 1, subseq 0,
 * flags 0, DAP_Connect(SWD). Rebuild it from the field offsets. */
static void test_doc_vector(void) {
    static const uint8_t frame[] = {
        0xA5u, 0x5Au, 0x01u, 0x20u, 0x00u, 0x11u, 0x02u, 0x00u, 0x05u,
        0x00u, 0x01u, 0x00u, 0x00u, 0x02u, 0x00u, 0x89u, 0xE1u,
    };
    uint8_t payload[WL_DAP_DATA_MAX];
    wl_parser_t parser;
    wl_frame_t decoded;

    payload[WL_DAP_OFF_SESSION] = 1u;
    payload[WL_DAP_OFF_SUBSEQ] = 0u;
    payload[WL_DAP_OFF_FLAGS] = 0u;
    payload[WL_DAP_OFF_PACKET + 0u] = 0x02u; /* ID_DAP_Connect */
    payload[WL_DAP_OFF_PACKET + 1u] = 0x00u; /* SWD */

    wl_parser_init(&parser);
    CHECK(wl_parser_feed(&parser, frame, sizeof(frame)) == sizeof(frame));
    CHECK(wl_parser_next(&parser, &decoded) == 1);
    CHECK(decoded.type == WL_TYPE_DAP_DATA);
    CHECK(decoded.len == 5u);
    CHECK(memcmp(decoded.payload, payload, 5) == 0);
}

int main(void) {
    test_layout();
    test_enum_values();
    test_seq_next();
    test_seq_after();
    test_doc_vector();

    if (g_failures != 0) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all DAP protocol tests passed\n");
    return 0;
}
