// Host stand-in: "decodes" any text to a signature of the right length.
#pragma once

#include <cstddef>

inline int mbedtls_base64_decode(unsigned char* out, size_t size, size_t* len,
                                 const unsigned char* in, size_t inLen) {
  *len = size < 256 ? size : 256;
  for (size_t i = 0; i < *len; ++i) out[i] = inLen > 0 ? in[0] : 0;
  return 0;
}
