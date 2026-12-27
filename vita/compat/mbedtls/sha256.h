#pragma once
#include <stddef.h>
typedef struct { int dummy; } mbedtls_sha256_context;
static inline void mbedtls_sha256_init(mbedtls_sha256_context *) {}
static inline void mbedtls_sha256_free(mbedtls_sha256_context *) {}
static inline int mbedtls_sha256_starts(mbedtls_sha256_context *, int) { return 0; }
static inline int mbedtls_sha256_update(mbedtls_sha256_context *, const unsigned char *, size_t) { return 0; }
static inline int mbedtls_sha256_finish(mbedtls_sha256_context *, unsigned char[32]) { return 0; }
