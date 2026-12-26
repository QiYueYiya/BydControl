#include "byd_legacy_frames.h"

#include <string.h>

#include "byd_crc.h"

const uint8_t byd_legacy_wake[7] = {0x5a, 0xa5, 0xd5, 0x00, 0x00, 0xf5, 0xfa};
const uint8_t byd_legacy_version[BYD_FRAME_LEN] = {
    0x5a, 0xa5, 0xd1, 0x01, 0x4a, 0xec, 0x29, 0xcd, 0xba, 0xab,
    0xf2, 0xfb, 0xe3, 0x46, 0x7c, 0xc2, 0x54, 0xc5, 0xf5, 0xfa,
};

void byd_legacy_rx_reset(byd_legacy_rx_t *rx)
{
  memset(rx, 0, sizeof(*rx));
}

void byd_legacy_rx_feed(byd_legacy_rx_t *rx, const uint8_t *data, size_t len,
                        byd_legacy_payload_fn emit, void *arg)
{
  while (len--) {
    rx->buf[rx->len++] = *data++;
    if (rx->len < BYD_FRAME_LEN) continue;
    const uint8_t *frame = rx->buf;
    bool header = (frame[0] == 0xa5 && frame[1] == 0x5a) ||
                  (frame[0] == 0xb5 && frame[1] == 0x5b);
    if (header && frame[18] == 0xf5 && frame[19] == 0xfa && byd_crc8(frame, 17) == frame[17]) {
      if (emit) emit(frame + 2, arg);
      rx->len = 0;
    } else {
      --rx->len;
      memmove(rx->buf, rx->buf + 1, rx->len);
    }
  }
}

bool byd_legacy_parse_version(const uint8_t reply[BYD_LEGACY_REPLY_LEN])
{
  return reply[0] == BYD_LEGACY_RSP_VERSION && reply[1] == 1;
}

bool byd_legacy_parse_ka(const uint8_t reply[BYD_LEGACY_REPLY_LEN], uint16_t *g2)
{
  *g2 = (uint16_t)(((uint16_t)reply[3] << 8) | reply[4]);
  return reply[0] == BYD_LEGACY_RSP_KA && *g2 != 0 && (reply[9] == 0 || reply[9] == 0xff);
}

bool byd_legacy_parse_auth_reply(const uint8_t reply[BYD_LEGACY_REPLY_LEN], uint8_t *kind, uint8_t *status)
{
  if (reply[0] != BYD_LEGACY_RSP_AUTH) return false;
  if (reply[1] != BYD_LEGACY_AUTH_UID && reply[1] != BYD_LEGACY_AUTH_PWD) return false;
  if (kind) *kind = reply[1];
  if (status) *status = reply[2];
  return true;
}

bool byd_legacy_parse_auth(const uint8_t reply[BYD_LEGACY_REPLY_LEN])
{
  return reply[0] == BYD_LEGACY_RSP_AUTH && reply[1] == BYD_LEGACY_AUTH_PWD && reply[2] == 1;
}

bool byd_legacy_parse_control(const uint8_t reply[BYD_LEGACY_REPLY_LEN], uint8_t cmd, uint8_t *status)
{
  if (reply[0] != BYD_LEGACY_RSP_CONTROL || reply[1] != 0xe5 || reply[2] != cmd) return false;
  *status = reply[3];
  return true;
}
