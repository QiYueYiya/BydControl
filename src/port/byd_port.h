#pragma once

// Platform capability hooks for the portable protocol and control layers.
//
// Protocol and control code (src/protocol/*, src/control/*) must stay free of
// Arduino, ESP-IDF, FreeRTOS and mbedtls headers. They reach platform
// services only through this file.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// AES-128 and SHA-256 primitives injected by the host port.
//
// The protocol layer calls aes128_setkey_enc, then one or more ecb/cbc calls
// on the same configured key. Implementations must reject len % 16 != 0.
typedef struct {
  void *ctx;
  bool (*aes128_setkey_enc)(void *ctx, const uint8_t key[16]);
  bool (*aes128_ecb)(void *ctx, const uint8_t in[16], uint8_t out[16]);
  bool (*aes128_cbc)(void *ctx, uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len);
  bool (*sha256)(void *ctx, const uint8_t *data, size_t len, uint8_t out[32]);
} byd_port_crypto_t;

// 64-bit monotonic millisecond clock. Without an installed hook the clock
// returns 0; tests inject a virtual clock.
typedef struct {
  void *ctx;
  int64_t (*now_ms)(void *ctx);
} byd_port_time_t;

// Cryptographic random bytes (DK application nonce). Must return false when
// the host cannot provide entropy.
typedef struct {
  void *ctx;
  bool (*random_bytes)(void *ctx, uint8_t *out, size_t len);
} byd_port_random_t;

// Copies the table; the pointer need not stay valid after the call.
void byd_port_set_crypto(const byd_port_crypto_t *crypto);
const byd_port_crypto_t *byd_port_crypto(void);

void byd_port_set_time(const byd_port_time_t *time);
int64_t byd_port_now_ms(void);

void byd_port_set_random(const byd_port_random_t *random);
bool byd_port_random(uint8_t *out, size_t len);

// Arduino-ESP32 port (src/port/byd_port_arduino.cpp). Installs the esp_timer
// clock, esp_fill_random entropy source and PSA Crypto AES-128 / SHA-256
// hooks. Only linked on Arduino-ESP32; BydControl::begin() calls it there.
void byd_port_arduino_install(void);

// Best-effort wipe for key material and decrypted buffers.
void byd_zeroize(void *data, size_t len);

#ifdef __cplusplus
}
#endif
