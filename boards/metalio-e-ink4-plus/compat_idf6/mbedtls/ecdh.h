#pragma once
#ifndef MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#endif
#include <mbedtls/private/ecp.h>
#include <mbedtls/private/bignum.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int mbedtls_ecdh_gen_public(
    mbedtls_ecp_group *grp, mbedtls_mpi *d, mbedtls_ecp_point *Q,
    int (*f_rng)(void *, unsigned char *, size_t), void *p_rng
) {
    return mbedtls_ecp_gen_keypair(grp, d, Q, f_rng, p_rng);
}

static inline int mbedtls_ecdh_compute_shared(
    mbedtls_ecp_group *grp, mbedtls_mpi *z, const mbedtls_ecp_point *Q, const mbedtls_mpi *d,
    int (*f_rng)(void *, unsigned char *, size_t), void *p_rng
) {
    mbedtls_ecp_point P;
    mbedtls_ecp_point_init(&P);
    int ret = mbedtls_ecp_mul(grp, &P, d, Q, f_rng, p_rng);
    if (ret == 0) {
        ret = mbedtls_mpi_copy(z, &P.MBEDTLS_PRIVATE(X));
    }
    mbedtls_ecp_point_free(&P);
    return ret;
}

#ifdef __cplusplus
}
#endif
