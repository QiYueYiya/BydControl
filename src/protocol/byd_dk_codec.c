#include "byd_dk_codec.h"

#include <string.h>

#include "byd_crc.h"
#include "byd_lock_report.h"
#include "port/byd_port.h"

const uint8_t byd_dk_wake_frame[7] = {0x5a, 0xa5, 0xd5, 0, 0, 0xf5, 0xfa};

void byd_dk_session_reset(byd_dk_session_t *session)
{
  byd_zeroize(session, sizeof(*session));
}

static void double_block(uint8_t block[16])
{
  unsigned reduce = block[0] & 0x80;
  for (size_t i = 0; i < 15; ++i) block[i] = (uint8_t)((block[i] << 1) | (block[i + 1] >> 7));
  block[15] = (uint8_t)((block[15] << 1) ^ (reduce ? 0x87 : 0));
}

bool byd_dk_cmac(const uint8_t key[BYD_DK_KEY_LEN], const uint8_t *data, size_t len,
                 uint8_t mac[BYD_DK_MAC_LEN])
{
  const byd_port_crypto_t *c = byd_port_crypto();
  if (!c->aes128_setkey_enc || !c->aes128_ecb) return false;

  uint8_t subkey[16] = {0}, chain[16] = {0}, block[16] = {0};
  bool ok = c->aes128_setkey_enc(c->ctx, key) && c->aes128_ecb(c->ctx, block, subkey);
  if (ok) double_block(subkey);
  while (ok && len > 16) {
    for (size_t i = 0; i < 16; ++i) block[i] = chain[i] ^ data[i];
    ok = c->aes128_ecb(c->ctx, block, chain);
    data += 16;
    len -= 16;
  }
  if (ok) {
    memset(block, 0, sizeof(block));
    if (len) memcpy(block, data, len);
    if (len < 16) {
      block[len] = 0x80;
      double_block(subkey);
    }
    for (size_t i = 0; i < 16; ++i) block[i] ^= chain[i] ^ subkey[i];
    ok = c->aes128_ecb(c->ctx, block, mac);
  }
  byd_zeroize(subkey, sizeof(subkey));
  byd_zeroize(chain, sizeof(chain));
  byd_zeroize(block, sizeof(block));
  return ok;
}

bool byd_dk_derive(byd_dk_session_t *session, const uint8_t *dk, size_t len)
{
  if (!dk || !len || len > BYD_DK_MAX_LEN) return false;
  const byd_port_crypto_t *c = byd_port_crypto();
  if (!c->sha256) return false;

  uint8_t input[BYD_DK_MAX_LEN + BYD_DK_IV_LEN], digest[32];
  memcpy(input, dk, len);
  memcpy(input + len, session->iv, sizeof(session->iv));
  bool ok = c->sha256(c->ctx, input, len + sizeof(session->iv), digest);
  if (ok) {
    memcpy(session->aes_key, digest, BYD_DK_KEY_LEN);
    memcpy(session->cmac_key, digest + BYD_DK_KEY_LEN, BYD_DK_KEY_LEN);
  }
  byd_zeroize(input, sizeof(input));
  byd_zeroize(digest, sizeof(digest));
  return ok;
}

void byd_dk_exchange_frame(const byd_dk_session_t *session, uint8_t slot, uint8_t frame[BYD_FRAME_LEN])
{
  frame[0] = 0x5a;
  frame[1] = 0xa5;
  frame[2] = 0xd6;
  memcpy(frame + 3, session->iv + 8, 8);
  frame[11] = slot;
  memset(frame + 12, 0xff, 5);
  frame[17] = byd_crc8(frame, 17);
  frame[18] = 0xf5;
  frame[19] = 0xfa;
}

bool byd_dk_parse_exchange(byd_dk_session_t *session, const uint8_t *p, size_t len,
                           uint8_t *key_state, uint8_t *crc_ok)
{
  if (!session || !p || len < 12 || p[0] != 0x2a || p[1] != 0xd6) return false;
  if (key_state) *key_state = p[2];
  if (crc_ok) *crc_ok = p[11];
  memcpy(session->iv, p + 3, 8);
  return true;
}

static bool seal(const byd_dk_session_t *session, uint8_t plain[16], uint8_t frame[BYD_FRAME_LEN])
{
  const byd_port_crypto_t *c = byd_port_crypto();
  if (!c->aes128_setkey_enc || !c->aes128_cbc) {
    byd_zeroize(plain, 16);
    return false;
  }
  uint8_t mac[16], iv[16];
  bool ok = byd_dk_cmac(session->cmac_key, plain, 12, mac);
  if (ok) {
    memcpy(plain + 12, mac, 4);
    memcpy(iv, session->iv, sizeof(iv));
    ok = c->aes128_setkey_enc(c->ctx, session->aes_key) &&
         c->aes128_cbc(c->ctx, iv, plain, frame + 2, 16);
  }
  frame[0] = 0x5b;
  frame[1] = 0xb5;
  frame[18] = 0xf5;
  frame[19] = 0xfa;
  byd_zeroize(mac, sizeof(mac));
  byd_zeroize(iv, sizeof(iv));
  byd_zeroize(plain, 16);
  return ok;
}

bool byd_dk_auth_frame(const byd_dk_session_t *session, uint8_t frame[BYD_FRAME_LEN])
{
  uint8_t plain[16];
  memset(plain, 0xff, 12);
  plain[0] = 0xd8;
  return seal(session, plain, frame);
}

bool byd_dk_subscribe_lock(const byd_dk_session_t *session, uint8_t frame[BYD_FRAME_LEN])
{
  uint8_t plain[16] = {0xd2, 1, 4, BYD_CAR_LOCK, 0};
  memset(plain + 5, 0xff, 7);
  return seal(session, plain, frame);
}

bool byd_dk_control_frame(byd_dk_session_t *session, uint8_t cmd, uint8_t frame[BYD_FRAME_LEN])
{
  uint8_t plain[16];
  uint16_t next = session->counter == UINT16_MAX ? 1 : (uint16_t)(session->counter + 1);
  memset(plain, 0xff, 12);
  plain[0] = 0xe5;
  plain[1] = cmd;
  plain[2] = (uint8_t)(next >> 8);
  plain[3] = (uint8_t)next;
  if (cmd == 0x03) plain[4] = 0;
  if (!seal(session, plain, frame)) return false;
  session->counter = next;
  return true;
}

bool byd_dk_parse_auth(const uint8_t *p, size_t len, uint8_t *result)
{
  if (!p || len < 3 || p[0] != 0x2b || p[1] != 0xd8) return false;
  if (result) *result = p[2];
  return true;
}

bool byd_dk_parse_ack(const uint8_t *p, size_t len, uint8_t cmd, uint8_t *result)
{
  if (!p || len < 4 || p[0] != 0x24 || p[1] != 0xe5 || p[2] != cmd) return false;
  if (result) *result = p[3];
  return true;
}

void byd_dk_rx_reset(byd_dk_reassembler_t *rx)
{
  memset(rx, 0, sizeof(*rx));
}

void byd_dk_feed(byd_dk_reassembler_t *rx, const uint8_t *data, size_t len,
                 byd_dk_payload_fn callback, void *arg)
{
  while (len--) {
    rx->frame[rx->len++] = *data++;
    if (rx->len < sizeof(rx->frame)) continue;
    const uint8_t *f = rx->frame;
    bool header = (f[0] == 0xa5 && f[1] == 0x5a) || (f[0] == 0xb5 && f[1] == 0x5b);
    if (header && f[18] == 0xf5 && f[19] == 0xfa && byd_crc8(f, 17) == f[17]) {
      // Inbound payload is 15 data bytes plus the transport CRC at [17].
      if (callback) callback(f + 2, arg);
      rx->len = 0;
    } else {
      --rx->len;
      memmove(rx->frame, rx->frame + 1, rx->len);
    }
  }
}
