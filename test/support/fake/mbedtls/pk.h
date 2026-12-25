// Host stand-in: a signature is good when its text starts with 'G'.
#pragma once

#include <cstddef>

#define MBEDTLS_MD_SHA256 0
struct mbedtls_pk_context {
  int unused;
};
inline void mbedtls_pk_init(mbedtls_pk_context*) {}
inline void mbedtls_pk_free(mbedtls_pk_context*) {}
inline int mbedtls_pk_parse_public_key(mbedtls_pk_context*, const unsigned char*, size_t) {
  return 0;
}
inline int mbedtls_pk_verify(mbedtls_pk_context*, int, const unsigned char*, size_t,
                             const unsigned char* sig, size_t) {
  return sig[0] == 'G' ? 0 : -1;
}
