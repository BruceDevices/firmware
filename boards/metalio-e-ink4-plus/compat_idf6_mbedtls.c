#include <esp_idf_version.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)

#ifndef MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#endif

#include <esp_random.h>
#include <mbedtls/private/entropy.h>
#include <string.h>

void mbedtls_entropy_init(mbedtls_entropy_context *ctx) {
    if (ctx) memset(ctx, 0, sizeof(*ctx));
}

void mbedtls_entropy_free(mbedtls_entropy_context *ctx) {
    (void)ctx;
}

int mbedtls_entropy_add_source(
    mbedtls_entropy_context *ctx, mbedtls_entropy_f_source_ptr f_source, void *p_source,
    size_t threshold, int strong
) {
    (void)ctx;
    (void)f_source;
    (void)p_source;
    (void)threshold;
    (void)strong;
    return 0;
}

int mbedtls_entropy_func(void *data, unsigned char *output, size_t len) {
    (void)data;
    esp_fill_random(output, len);
    return 0;
}

#endif
