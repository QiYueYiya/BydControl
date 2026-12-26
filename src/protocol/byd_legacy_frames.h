#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "byd_config.h"

#ifdef __cplusplus
extern "C" {
#endif

// Fixed Legacy frames.
extern const uint8_t byd_legacy_wake[7];
extern const uint8_t byd_legacy_version[BYD_FRAME_LEN];

// Inbound opcodes carried in reply[0].
#define BYD_LEGACY_RSP_KA 0x20
#define BYD_LEGACY_RSP_AUTH 0x21
#define BYD_LEGACY_RSP_VERSION 0x22
#define BYD_LEGACY_RSP_CONTROL 0x24

// Inbound payload kinds inside 0x21 auth replies.
#define BYD_LEGACY_AUTH_UID 0xe1
#define BYD_LEGACY_AUTH_PWD 0xe2

typedef struct {
  uint8_t buf[BYD_FRAME_LEN];
  size_t len;
} byd_legacy_rx_t;

typedef void (*byd_legacy_payload_fn)(const uint8_t payload[BYD_LEGACY_REPLY_LEN], void *arg);

// Streaming frame reassembler: 5A A5 / 5B B5 header, 15-byte payload, CRC8 at
// index 17, F5 FA trailer. Scans byte-by-byte so arbitrary notification
// fragmentation is supported.
void byd_legacy_rx_reset(byd_legacy_rx_t *rx);
void byd_legacy_rx_feed(byd_legacy_rx_t *rx, const uint8_t *data, size_t len,
                        byd_legacy_payload_fn emit, void *arg);

bool byd_legacy_parse_version(const uint8_t reply[BYD_LEGACY_REPLY_LEN]);
bool byd_legacy_parse_ka(const uint8_t reply[BYD_LEGACY_REPLY_LEN], uint16_t *g2);
// Matches 0x21 + E1/E2. Status is reply[2].
bool byd_legacy_parse_auth_reply(const uint8_t reply[BYD_LEGACY_REPLY_LEN], uint8_t *kind, uint8_t *status);
// Matches 0x21 + E2 + status 1 (the acceptance condition).
bool byd_legacy_parse_auth(const uint8_t reply[BYD_LEGACY_REPLY_LEN]);
bool byd_legacy_parse_control(const uint8_t reply[BYD_LEGACY_REPLY_LEN], uint8_t cmd, uint8_t *status);

#ifdef __cplusplus
}
#endif
