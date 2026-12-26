#include "byd_port.h"

// Arduino-ESP32 4.0.0 port: esp_timer clock, hardware RNG and Mbed TLS 4 /
// PSA Crypto primitives. The protocol layer only sees the function table in
// byd_port.h. On other platforms this translation unit is empty so native
// tests and custom ports can provide their own hooks.

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <mbedtls/build_info.h>
#include <string.h>

#if !defined(MBEDTLS_VERSION_MAJOR) || (MBEDTLS_VERSION_MAJOR < 4)
#error "byd_port_arduino.cpp targets Arduino-ESP32 4.0.0 (Mbed TLS 4 / PSA Crypto)"
#else
#include <psa/crypto.h>
#endif

namespace {

struct ArduinoCryptoState {
  bool psa_ready;
  bool key_loaded;
  mbedtls_svc_key_id_t key_id;
};

ArduinoCryptoState g_crypto = {false, false, 0};

int64_t arduino_now_ms(void* ctx)
{
  (void)ctx;
  return (int64_t)(esp_timer_get_time() / 1000);
}

bool arduino_random_bytes(void* ctx, uint8_t* out, size_t len)
{
  (void)ctx;
  if (!out || !len) return false;
  esp_fill_random(out, len);
  return true;
}

bool ensure_psa(void)
{
  if (g_crypto.psa_ready) return true;
  if (psa_crypto_init() != PSA_SUCCESS) return false;
  g_crypto.psa_ready = true;
  return true;
}

bool arduino_aes_setkey(void* ctx, const uint8_t key[16])
{
  (void)ctx;
  if (!key || !ensure_psa()) return false;
  if (g_crypto.key_loaded) {
    psa_destroy_key(g_crypto.key_id);
    g_crypto.key_loaded = false;
  }

  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attr, 128);
  psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
  psa_set_key_algorithm(&attr, PSA_ALG_ECB_NO_PADDING);

  mbedtls_svc_key_id_t key_id = 0;
  psa_status_t st = psa_import_key(&attr, key, 16, &key_id);
  psa_reset_key_attributes(&attr);
  if (st != PSA_SUCCESS) return false;

  g_crypto.key_id = key_id;
  g_crypto.key_loaded = true;
  return true;
}

bool arduino_aes_ecb(void* ctx, const uint8_t in[16], uint8_t out[16])
{
  (void)ctx;
  if (!g_crypto.key_loaded || !in || !out) return false;

  // Multipart encryption keeps the raw single block (ECB has no IV/padding).
  psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
  psa_status_t st = psa_cipher_encrypt_setup(&op, g_crypto.key_id, PSA_ALG_ECB_NO_PADDING);
  if (st != PSA_SUCCESS) {
    psa_cipher_abort(&op);
    return false;
  }

  uint8_t tmp[32];
  size_t produced = 0;
  st = psa_cipher_update(&op, in, 16, tmp, sizeof(tmp), &produced);
  if (st == PSA_SUCCESS) {
    size_t finished = 0;
    st = psa_cipher_finish(&op, tmp + produced, sizeof(tmp) - produced, &finished);
    produced += finished;
  }
  psa_cipher_abort(&op);

  if (st != PSA_SUCCESS || produced != 16) {
    byd_zeroize(tmp, sizeof(tmp));
    return false;
  }
  memcpy(out, tmp, 16);
  byd_zeroize(tmp, sizeof(tmp));
  return true;
}

bool arduino_aes_cbc(void* ctx, uint8_t iv[16], const uint8_t* in, uint8_t* out, size_t len)
{
  if (!iv || !in || !out || len == 0 || (len % 16) != 0) return false;
  uint8_t block[16];
  uint8_t enc[16];
  for (size_t off = 0; off < len; off += 16) {
    for (size_t i = 0; i < 16; ++i) block[i] = (uint8_t)(in[off + i] ^ iv[i]);
    if (!arduino_aes_ecb(ctx, block, enc)) {
      byd_zeroize(block, sizeof(block));
      byd_zeroize(enc, sizeof(enc));
      return false;
    }
    memcpy(out + off, enc, 16);
    memcpy(iv, enc, 16);
  }
  byd_zeroize(block, sizeof(block));
  byd_zeroize(enc, sizeof(enc));
  return true;
}

bool arduino_sha256(void* ctx, const uint8_t* data, size_t len, uint8_t out[32])
{
  (void)ctx;
  if (!out || (!data && len != 0) || !ensure_psa()) return false;
  uint8_t digest[32];
  size_t digest_len = 0;
  psa_status_t st = psa_hash_compute(PSA_ALG_SHA_256, data, len, digest, sizeof(digest), &digest_len);
  if (st != PSA_SUCCESS || digest_len != sizeof(digest)) {
    byd_zeroize(digest, sizeof(digest));
    return false;
  }
  memcpy(out, digest, sizeof(digest));
  byd_zeroize(digest, sizeof(digest));
  return true;
}

}  // namespace

extern "C" void byd_port_arduino_install(void)
{
  static byd_port_time_t time_ops = {nullptr, &arduino_now_ms};
  static byd_port_random_t random_ops = {nullptr, &arduino_random_bytes};
  static byd_port_crypto_t crypto_ops = {nullptr, &arduino_aes_setkey, &arduino_aes_ecb,
                                         &arduino_aes_cbc, &arduino_sha256};
  byd_port_set_time(&time_ops);
  byd_port_set_random(&random_ops);
  byd_port_set_crypto(&crypto_ops);
}

#endif  // ARDUINO_ARCH_ESP32
