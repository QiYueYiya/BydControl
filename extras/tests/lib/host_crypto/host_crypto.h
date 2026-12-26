#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Installs a self-contained reference AES-128 + SHA-256 implementation into
// the library port hooks (for native tests only).
void host_crypto_install(void);

// Exposed for known-answer checks of the reference implementation itself.
void host_crypto_aes128_ecb(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void host_crypto_cmac(const uint8_t key[16], const uint8_t *data, size_t len, uint8_t mac[16]);

#ifdef __cplusplus
}
#endif
