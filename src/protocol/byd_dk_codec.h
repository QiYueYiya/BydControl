#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "byd_config.h"

// BydControl DK (new digital key) protocol layer.
//
// Frame layout mirrors the reference firmware byte for byte:
//   inbound  : 5A A5 | 15-byte plaintext payload | CRC8(frame[0..16]) at [17] | F5 FA
//   outbound : 5B B5 | 16-byte AES-CBC ciphertext [2..17] | F5 FA
// Crypto primitives come from byd_port.h (AES-128, SHA-256, no mbedtls here).

#ifdef __cplusplus
extern "C" {
#endif

#define BYD_DK_KEY_LEN 16
#define BYD_DK_MAC_LEN 16
#define BYD_DK_IV_LEN 16

typedef struct {
  uint8_t iv[BYD_DK_IV_LEN];  // Vehicle nonce (8) followed by application nonce (8)
  uint8_t aes_key[BYD_DK_KEY_LEN];
  uint8_t cmac_key[BYD_DK_KEY_LEN];
  uint16_t counter;
} byd_dk_session_t;

typedef struct {
  size_t len;
  uint8_t frame[BYD_FRAME_LEN];
} byd_dk_reassembler_t;

typedef void (*byd_dk_payload_fn)(const uint8_t payload[BYD_DK_PAYLOAD_LEN], void *arg);

extern const uint8_t byd_dk_wake_frame[7];

// Clears all session key material and counter.
void byd_dk_session_reset(byd_dk_session_t *session);

// AES-CMAC over data (RFC 4493), 16-byte tag. Returns false when the crypto
// hooks are not installed or the primitive reports failure.
bool byd_dk_cmac(const uint8_t key[BYD_DK_KEY_LEN], const uint8_t *data, size_t len,
                 uint8_t mac[BYD_DK_MAC_LEN]);

// Derives AES and CMAC keys from SHA256(dk || session->iv).
bool byd_dk_derive(byd_dk_session_t *session, const uint8_t *dk, size_t len);

// D6 exchange request: 5A A5 D6 + app nonce (iv[8..15]) + slot + FF*5 + CRC8 + F5 FA.
void byd_dk_exchange_frame(const byd_dk_session_t *session, uint8_t slot, uint8_t frame[BYD_FRAME_LEN]);

// Validates a 0x2A D6 reply and stores the vehicle nonce in session->iv[0..7].
bool byd_dk_parse_exchange(byd_dk_session_t *session, const uint8_t *payload, size_t len,
                           uint8_t *key_state, uint8_t *crc_ok);

// Seals an outbound frame (D8 auth, lock subscription, E5 control).
bool byd_dk_auth_frame(const byd_dk_session_t *session, uint8_t frame[BYD_FRAME_LEN]);
bool byd_dk_subscribe_lock(const byd_dk_session_t *session, uint8_t frame[BYD_FRAME_LEN]);
// Increments the 16-bit counter (65535 wraps to 1) only when sealing succeeds.
bool byd_dk_control_frame(byd_dk_session_t *session, uint8_t cmd, uint8_t frame[BYD_FRAME_LEN]);

bool byd_dk_parse_auth(const uint8_t *payload, size_t len, uint8_t *result);
bool byd_dk_parse_ack(const uint8_t *payload, size_t len, uint8_t cmd, uint8_t *result);

void byd_dk_rx_reset(byd_dk_reassembler_t *rx);
void byd_dk_feed(byd_dk_reassembler_t *rx, const uint8_t *data, size_t len,
                 byd_dk_payload_fn callback, void *arg);

#ifdef __cplusplus
}
#endif
