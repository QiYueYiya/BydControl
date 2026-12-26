#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "byd_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BYD_LEGACY_SEED_LEN 16
#define BYD_LEGACY_KA_LEN 20

// Fixed KA frame. Its bytes also encode the Legacy DH parameters:
// g = ka[5..6] = 0x0773, p = ka[9..10] = 0xFE27, A = ka[13..14] = 0xEC4A.
extern const uint8_t byd_legacy_ka[BYD_LEGACY_KA_LEN];

// Shared-secret extraction: seed = CRC32-derived blocks of g2^a mod p.
void byd_legacy_derive_seed(uint16_t g2, uint8_t seed[BYD_LEGACY_SEED_LEN]);

// Two-block TEA transform used to seal Legacy frames [2..17].
// in and out may alias.
void byd_legacy_transform16(const uint8_t in[16], const uint8_t seed[16], uint8_t out[16]);

// Decodes the 28-hex-character Legacy password into the 14 protocol bytes.
// Accepts upper and lower case; hex28 must be NUL terminated at index 28.
bool byd_legacy_pwd_decode(const char *hex28, uint8_t out[BYD_LEGACY_PWD_LEN]);

void byd_legacy_build_uid_frame(const uint8_t uid11[BYD_LEGACY_UID_LEN], const uint8_t seed[16],
                                uint8_t out[BYD_FRAME_LEN]);
void byd_legacy_build_pwd_frame(const uint8_t pwd14[BYD_LEGACY_PWD_LEN], const uint8_t seed[16],
                                uint8_t out[BYD_FRAME_LEN]);
bool byd_legacy_subscribe_lock(const uint8_t seed[16], uint8_t out[BYD_FRAME_LEN]);
void byd_legacy_build_ctrl_frame(uint8_t cmd, uint16_t counter, const uint8_t uid11[BYD_LEGACY_UID_LEN],
                                 const uint8_t pwd14[BYD_LEGACY_PWD_LEN], const uint8_t seed[16],
                                 uint8_t out[BYD_FRAME_LEN]);

// Built-in known-answer check (CRC8/CRC32, DH output, seed vectors, transform,
// UID frame). Referenced by tests and usable as a startup sanity check.
bool byd_legacy_selftest(void);

#ifdef __cplusplus
}
#endif
