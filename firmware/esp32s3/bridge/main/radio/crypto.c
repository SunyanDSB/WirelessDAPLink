#include "radio/crypto.h"

#include <string.h>

#include "esp_log.h"
#include "mbedtls/md.h"

#include "wl_keys.h"

#define TAG "crypto"

static const uint8_t k_product_key[WL_PRODUCT_KEY_SIZE] = WL_PRODUCT_KEY;
static uint8_t s_pmk[16];

static void derive(const char *label, const uint8_t *data, size_t len,
                   uint8_t out[16])
{
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    const mbedtls_md_info_t *info =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (info == NULL || mbedtls_md_setup(&ctx, info, 1) != 0) {
        ESP_LOGE(TAG, "mbedtls setup failed");
        mbedtls_md_free(&ctx);
        memset(out, 0, 16);
        return;
    }

    uint8_t full[32];
    (void)mbedtls_md_hmac_starts(&ctx, k_product_key, sizeof(k_product_key));
    (void)mbedtls_md_hmac_update(&ctx, (const uint8_t *)label, strlen(label));
    if (len != 0) {
        (void)mbedtls_md_hmac_update(&ctx, data, len);
    }
    (void)mbedtls_md_hmac_finish(&ctx, full);
    mbedtls_md_free(&ctx);

    memcpy(out, full, 16);
    memset(full, 0, sizeof(full));
}

void crypto_init(void)
{
    derive(WL_PMK_LABEL, NULL, 0, s_pmk);
}

const uint8_t *crypto_pmk(void)
{
    return s_pmk;
}

void crypto_lmk(const uint8_t mac[6], uint8_t out[16])
{
    derive(WL_LMK_LABEL, mac, 6, out);
}
