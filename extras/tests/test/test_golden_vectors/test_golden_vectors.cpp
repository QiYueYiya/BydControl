#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "host_crypto.h"
#include "port/byd_port.h"
#include "protocol/byd_crc.h"
#include "protocol/byd_dk_codec.h"
#include "protocol/byd_legacy_crypto.h"
#include "protocol/byd_legacy_frames.h"

extern "C" void setUp(void) { host_crypto_install(); }
extern "C" void tearDown(void) {}

static unsigned hex_nibble(char c) {
  if (c >= 'a' && c <= 'f') return (unsigned)(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return (unsigned)(c - 'A' + 10);
  return (unsigned)(c - '0');
}

static void expect_hex(const uint8_t* data, size_t len, const char* hex) {
  TEST_ASSERT_EQUAL_UINT(strlen(hex), len * 2);
  for (size_t i = 0; i < len; ++i) {
    uint8_t want = (uint8_t)((hex_nibble(hex[2 * i]) << 4) | hex_nibble(hex[2 * i + 1]));
    if (data[i] != want) {
      char msg[96];
      snprintf(msg, sizeof(msg), "byte %u: got %02X want %02X", (unsigned)i, data[i], want);
      TEST_FAIL_MESSAGE(msg);
    }
  }
}

static void test_crc_vectors(void) {
  const uint8_t text[] = "123456789";
  TEST_ASSERT_EQUAL_UINT8(0xf4, byd_crc8(text, sizeof(text) - 1));
  TEST_ASSERT_EQUAL_UINT32(UINT32_C(0xcbf43926), byd_crc32(text, sizeof(text) - 1));
  TEST_ASSERT_EQUAL_UINT8(0x00, byd_crc8(text, 0));
  TEST_ASSERT_EQUAL_UINT32(0, byd_crc32(text, 0));
  TEST_ASSERT_EQUAL_UINT8(byd_legacy_ka[17], byd_crc8(byd_legacy_ka, 17));
}

static void test_host_crypto_reference_vectors(void) {
  // FIPS-197 Appendix C.1
  const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                           0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
  const uint8_t plain[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                             0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  uint8_t out[16];
  host_crypto_aes128_ecb(key, plain, out);
  expect_hex(out, sizeof(out), "69c4e0d86a7b0430d8cdb78070b4c55a");

  // RFC 4493 CMAC vectors, checked through the library implementation too.
  const uint8_t cmac_key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
                                0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
  const uint8_t msg[64] = {
      0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
      0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
      0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
      0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10,
  };
  uint8_t mac[16];
  byd_dk_cmac(cmac_key, msg, 0, mac);
  expect_hex(mac, 16, "bb1d6929e95937287fa37d129b756746");
  byd_dk_cmac(cmac_key, msg, 16, mac);
  expect_hex(mac, 16, "070a16b46b4d4144f79bdd9dd04a287c");
  byd_dk_cmac(cmac_key, msg, 40, mac);
  expect_hex(mac, 16, "dfa66747de9ae63030ca32611497c827");
  byd_dk_cmac(cmac_key, msg, 64, mac);
  expect_hex(mac, 16, "51f0bebf7e3b9d92fc49741779363cfe");

  // The reference helper must agree.
  host_crypto_cmac(cmac_key, msg, 40, out);
  expect_hex(out, 16, "dfa66747de9ae63030ca32611497c827");

  // Direct SHA-256 hook check and derivation with a short key.
  const byd_port_crypto_t* crypto = byd_port_crypto();
  TEST_ASSERT_NOT_NULL(crypto->sha256);
  uint8_t abc[3] = {'a', 'b', 'c'};
  uint8_t sha_out[32];
  TEST_ASSERT_TRUE(crypto->sha256(crypto->ctx, abc, sizeof(abc), sha_out));
  expect_hex(sha_out, sizeof(sha_out), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  byd_dk_session_t session = {};
  TEST_ASSERT_TRUE(byd_dk_derive(&session, abc, sizeof(abc)));
  expect_hex(session.aes_key, 16, "9f9dadcdb7dad3772b609c72ac73b216");
  expect_hex(session.cmac_key, 16, "5e2773d8dc3c7995087725d3d0ad244a");
}

static void test_legacy_seed_and_transform_vectors(void) {
  TEST_ASSERT_TRUE(byd_legacy_selftest());

  struct Vector {
    uint16_t g2;
    const char* seed;
  };
  const Vector vectors[] = {
      {0x0000, "ff12d941e6dda1e891061b25ff12d941"},
      {0x0001, "6922de36e6dda1e891061b256922de36"},
      {0x0002, "383a096de6dda1e891061b25d373d7af"},
      {0x8001, "503ed0d4e6dda1e891061b2522ba5d0d"},
      {0xfe27, "ff12d941e6dda1e891061b25a76bec6e"},
      {0xffff, "45c7b49be6dda1e891061b250000ffff"},
  };
  uint8_t seed[16];
  for (const Vector& v : vectors) {
    byd_legacy_derive_seed(v.g2, seed);
    expect_hex(seed, sizeof(seed), v.seed);
  }

  uint8_t input[16], out[16];
  for (uint8_t i = 0; i < 16; ++i) input[i] = (uint8_t)(i + 1);
  byd_legacy_transform16(input, input, out);
  expect_hex(out, sizeof(out), "8a4ac4d1464d199d4809952e3b81b6b7");
}

static void test_legacy_frame_vectors(void) {
  uint8_t seed[16];
  byd_legacy_derive_seed(0x8001, seed);

  const uint8_t uid[BYD_LEGACY_UID_LEN] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A'};
  const uint8_t pwd[BYD_LEGACY_PWD_LEN] = {'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 'a', 'b', 'c', 'd'};
  uint8_t frame[BYD_FRAME_LEN];

  byd_legacy_build_uid_frame(uid, seed, frame);
  expect_hex(frame, sizeof(frame), "5bb5e9c867582af3a58e79ef37657743bfc8f5fa");

  static const uint8_t uid_zero[] = "00000000000";
  byd_legacy_build_uid_frame(uid_zero, seed, frame);
  expect_hex(frame, sizeof(frame), "5bb5dd0bef085d2cf568e854ef6bdbeb99baf5fa");

  byd_legacy_build_pwd_frame(pwd, seed, frame);
  expect_hex(frame, sizeof(frame), "5bb57064c4d9e268a5b49b38420c7fe0b837f5fa");

  TEST_ASSERT_TRUE(byd_legacy_subscribe_lock(seed, frame));
  expect_hex(frame, sizeof(frame), "5bb5a89fe75a000c58c4e42cc9a7328b5e5bf5fa");

  byd_legacy_build_ctrl_frame(0x07, 0x0042, uid, pwd, seed, frame);
  expect_hex(frame, sizeof(frame), "5bb527e775bb218e6193b3e7f17d100f154ff5fa");

  byd_legacy_build_ctrl_frame(0x03, 0x1234, uid, pwd, seed, frame);
  expect_hex(frame, sizeof(frame), "5bb53dffa4d8a54f296456c07434569c3e97f5fa");

  byd_legacy_build_ctrl_frame(0x05, 0xffff, uid, pwd, seed, frame);
  expect_hex(frame, sizeof(frame), "5bb5c337b758019b2c7a3bd441849ef7c4caf5fa");

  // 28-character hex password decodes to the 14 protocol bytes (either case).
  uint8_t pwd14[BYD_LEGACY_PWD_LEN];
  const uint8_t expected[BYD_LEGACY_PWD_LEN] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01,
                                                0x23, 0x45, 0x67, 0x89, 0xaa, 0xbb, 0xcc};
  TEST_ASSERT_TRUE(byd_legacy_pwd_decode("aAbBcCdDeEfF0123456789aAbBcC", pwd14));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, pwd14, BYD_LEGACY_PWD_LEN);
  TEST_ASSERT_TRUE(byd_legacy_pwd_decode("AABBCCDDEEFF0123456789AABBCC", pwd14));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, pwd14, BYD_LEGACY_PWD_LEN);
  TEST_ASSERT_FALSE(byd_legacy_pwd_decode("AABBCCDDEEFF0123456789AABBCCD", pwd14));
  TEST_ASSERT_FALSE(byd_legacy_pwd_decode("AABBCCDDEEFF0123456789AABBCCG", pwd14));
  char unterminated[BYD_LEGACY_PWD_HEX_LEN + 1];
  memset(unterminated, 'a', sizeof(unterminated));
  TEST_ASSERT_FALSE(byd_legacy_pwd_decode(unterminated, pwd14));
}

struct LegacyCapture {
  uint8_t last[BYD_LEGACY_REPLY_LEN];
  int count;
};

static void legacy_capture(const uint8_t payload[BYD_LEGACY_REPLY_LEN], void* arg) {
  LegacyCapture* cap = (LegacyCapture*)arg;
  memcpy(cap->last, payload, BYD_LEGACY_REPLY_LEN);
  ++cap->count;
}

static void build_legacy_inbound(uint8_t frame[BYD_FRAME_LEN], uint8_t header0, uint8_t header1,
                                 const uint8_t payload[BYD_LEGACY_REPLY_LEN]) {
  memset(frame, 0, BYD_FRAME_LEN);
  frame[0] = header0;
  frame[1] = header1;
  memcpy(frame + 2, payload, BYD_LEGACY_REPLY_LEN);
  frame[17] = byd_crc8(frame, 17);
  frame[18] = 0xf5;
  frame[19] = 0xfa;
}

static void test_legacy_reassembler_and_parsers(void) {
  uint8_t payload[BYD_LEGACY_REPLY_LEN] = {0x24, 0xe5, 0x07, 0x01};
  for (size_t i = 4; i < BYD_LEGACY_REPLY_LEN; ++i) payload[i] = (uint8_t)(0xa0 + i);
  uint8_t frame[BYD_FRAME_LEN];
  build_legacy_inbound(frame, 0xb5, 0x5b, payload);

  const size_t chunks[] = {1, 2, 5, 20};
  for (size_t chunk : chunks) {
    byd_legacy_rx_t rx = {};
    LegacyCapture cap = {};
    byd_legacy_rx_reset(&rx);
    for (size_t off = 0; off < sizeof(frame); off += chunk) {
      size_t n = sizeof(frame) - off < chunk ? sizeof(frame) - off : chunk;
      byd_legacy_rx_feed(&rx, frame + off, n, legacy_capture, &cap);
    }
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, cap.last, BYD_LEGACY_REPLY_LEN);
  }

  // A5 5A header is accepted as well.
  build_legacy_inbound(frame, 0xa5, 0x5a, payload);
  {
    byd_legacy_rx_t rx = {};
    LegacyCapture cap = {};
    byd_legacy_rx_feed(&rx, frame, sizeof(frame), legacy_capture, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
  }

  // Leading garbage is skipped without losing the frame.
  uint8_t noisy[3 + BYD_FRAME_LEN] = {0x00, 0xff, 0x5b};
  memcpy(noisy + 3, frame, BYD_FRAME_LEN);
  {
    byd_legacy_rx_t rx = {};
    LegacyCapture cap = {};
    byd_legacy_rx_feed(&rx, noisy, sizeof(noisy), legacy_capture, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, cap.last, BYD_LEGACY_REPLY_LEN);
  }

  // Corrupted CRC or trailer is rejected.
  build_legacy_inbound(frame, 0xb5, 0x5b, payload);
  frame[17] ^= 0x01;
  {
    byd_legacy_rx_t rx = {};
    LegacyCapture cap = {};
    byd_legacy_rx_feed(&rx, frame, sizeof(frame), legacy_capture, &cap);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
  }
  build_legacy_inbound(frame, 0xb5, 0x5b, payload);
  frame[18] = 0x00;
  {
    byd_legacy_rx_t rx = {};
    LegacyCapture cap = {};
    byd_legacy_rx_feed(&rx, frame, sizeof(frame), legacy_capture, &cap);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
  }

  // Reply parsers.
  uint8_t reply[BYD_LEGACY_REPLY_LEN] = {};
  reply[0] = BYD_LEGACY_RSP_VERSION;
  reply[1] = 1;
  TEST_ASSERT_TRUE(byd_legacy_parse_version(reply));
  reply[1] = 0;
  TEST_ASSERT_FALSE(byd_legacy_parse_version(reply));
  reply[0] = BYD_LEGACY_RSP_KA;
  reply[1] = 1;
  TEST_ASSERT_FALSE(byd_legacy_parse_version(reply));

  memset(reply, 0, sizeof(reply));
  reply[0] = BYD_LEGACY_RSP_KA;
  reply[3] = 0x80;
  reply[4] = 0x01;
  reply[9] = 0x00;
  uint16_t g2 = 0;
  TEST_ASSERT_TRUE(byd_legacy_parse_ka(reply, &g2));
  TEST_ASSERT_EQUAL_HEX16(0x8001, g2);
  reply[9] = 0xff;
  TEST_ASSERT_TRUE(byd_legacy_parse_ka(reply, &g2));
  reply[9] = 0x01;
  TEST_ASSERT_FALSE(byd_legacy_parse_ka(reply, &g2));
  reply[9] = 0x00;
  reply[3] = 0;
  reply[4] = 0;
  TEST_ASSERT_FALSE(byd_legacy_parse_ka(reply, &g2));
  reply[0] = 0x21;
  reply[3] = 0x12;
  reply[4] = 0x34;
  TEST_ASSERT_FALSE(byd_legacy_parse_ka(reply, &g2));

  memset(reply, 0, sizeof(reply));
  reply[0] = BYD_LEGACY_RSP_AUTH;
  reply[1] = BYD_LEGACY_AUTH_UID;
  reply[2] = 1;
  uint8_t kind = 0, status = 0;
  TEST_ASSERT_TRUE(byd_legacy_parse_auth_reply(reply, &kind, &status));
  TEST_ASSERT_EQUAL_UINT8(BYD_LEGACY_AUTH_UID, kind);
  TEST_ASSERT_EQUAL_UINT8(1, status);
  TEST_ASSERT_FALSE(byd_legacy_parse_auth(reply));
  reply[1] = BYD_LEGACY_AUTH_PWD;
  reply[2] = 1;
  TEST_ASSERT_TRUE(byd_legacy_parse_auth_reply(reply, &kind, &status));
  TEST_ASSERT_TRUE(byd_legacy_parse_auth(reply));
  reply[2] = 0;
  TEST_ASSERT_TRUE(byd_legacy_parse_auth_reply(reply, &kind, &status));
  TEST_ASSERT_EQUAL_UINT8(0, status);
  TEST_ASSERT_FALSE(byd_legacy_parse_auth(reply));
  reply[1] = 0xd8;
  reply[2] = 1;
  TEST_ASSERT_FALSE(byd_legacy_parse_auth_reply(reply, &kind, &status));
  reply[0] = 0x24;
  reply[1] = BYD_LEGACY_AUTH_PWD;
  TEST_ASSERT_FALSE(byd_legacy_parse_auth(reply));

  memset(reply, 0, sizeof(reply));
  reply[0] = BYD_LEGACY_RSP_CONTROL;
  reply[1] = 0xe5;
  reply[2] = 0x07;
  reply[3] = 1;
  TEST_ASSERT_TRUE(byd_legacy_parse_control(reply, 0x07, &status));
  TEST_ASSERT_EQUAL_UINT8(1, status);
  TEST_ASSERT_FALSE(byd_legacy_parse_control(reply, 0x05, &status));
  reply[2] = 0x05;
  reply[3] = 2;
  TEST_ASSERT_TRUE(byd_legacy_parse_control(reply, 0x05, &status));
  TEST_ASSERT_EQUAL_UINT8(2, status);
  reply[1] = 0xe4;
  TEST_ASSERT_FALSE(byd_legacy_parse_control(reply, 0x05, &status));
  reply[1] = 0xe5;
  reply[0] = 0x21;
  TEST_ASSERT_FALSE(byd_legacy_parse_control(reply, 0x05, &status));
}

static void init_dk_vector_session(byd_dk_session_t* session) {
  memset(session, 0, sizeof(*session));
  const uint8_t iv[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                          0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  memcpy(session->iv, iv, sizeof(iv));
}

static void test_dk_derive_and_frames(void) {
  uint8_t dk[32];
  for (uint8_t i = 0; i < sizeof(dk); ++i) dk[i] = i;

  byd_dk_session_t session;
  init_dk_vector_session(&session);
  TEST_ASSERT_TRUE(byd_dk_derive(&session, dk, sizeof(dk)));
  expect_hex(session.aes_key, 16, "110a7585fc26c396520879d7319edb89");
  expect_hex(session.cmac_key, 16, "a7fa5d70c558855d172f0c9bbe97d9ca");
  TEST_ASSERT_FALSE(byd_dk_derive(&session, dk, 0));
  TEST_ASSERT_FALSE(byd_dk_derive(&session, dk, BYD_DK_MAX_LEN + 1));

  uint8_t frame[BYD_FRAME_LEN];

  // D6 exchange uses the application nonce (iv[8..15]) and key slot.
  byd_dk_exchange_frame(&session, 3, frame);
  expect_hex(frame, sizeof(frame), "5aa5d68899aabbccddeeff03ffffffffff40f5fa");

  // Frame[17] of sealed frames stays the last ciphertext byte.
  TEST_ASSERT_TRUE(byd_dk_auth_frame(&session, frame));
  expect_hex(frame, sizeof(frame), "5bb55e87035541eff0124844e4022c8effb6f5fa");

  TEST_ASSERT_TRUE(byd_dk_subscribe_lock(&session, frame));
  expect_hex(frame, sizeof(frame), "5bb55e4f61af4de666df69e94f98d2eedba7f5fa");

  session.counter = 0x12fe;
  TEST_ASSERT_TRUE(byd_dk_control_frame(&session, 0x07, frame));
  expect_hex(frame, sizeof(frame), "5bb5635f66ff633acfcb1039fe0719775fe0f5fa");
  TEST_ASSERT_EQUAL_HEX16(0x12ff, session.counter);

  // Counter wraps from 65535 to 1.
  session.counter = 0xffff;
  TEST_ASSERT_TRUE(byd_dk_control_frame(&session, 0x03, frame));
  expect_hex(frame, sizeof(frame), "5bb58e1a3feefb8acc19c072fb590c9a5526f5fa");
  TEST_ASSERT_EQUAL_HEX16(1, session.counter);

  session.counter = 0;
  TEST_ASSERT_TRUE(byd_dk_control_frame(&session, 0x05, frame));
  expect_hex(frame, sizeof(frame), "5bb523b27f92840267c101108d6b14e57f16f5fa");
  TEST_ASSERT_EQUAL_HEX16(1, session.counter);

  byd_dk_session_reset(&session);
  uint8_t zero[sizeof(session)] = {};
  TEST_ASSERT_EQUAL_MEMORY(zero, &session, sizeof(session));
}

struct DkCapture {
  uint8_t last[BYD_DK_PAYLOAD_LEN];
  int count;
};

static void dk_capture(const uint8_t payload[BYD_DK_PAYLOAD_LEN], void* arg) {
  DkCapture* cap = (DkCapture*)arg;
  memcpy(cap->last, payload, BYD_DK_PAYLOAD_LEN);
  ++cap->count;
}

static void build_dk_inbound(uint8_t frame[BYD_FRAME_LEN], uint8_t header0, uint8_t header1,
                             const uint8_t payload[15]) {
  memset(frame, 0, BYD_FRAME_LEN);
  frame[0] = header0;
  frame[1] = header1;
  memcpy(frame + 2, payload, 15);
  frame[17] = byd_crc8(frame, 17);
  frame[18] = 0xf5;
  frame[19] = 0xfa;
}

static void test_dk_parsers_and_reassembler(void) {
  byd_dk_session_t session;
  init_dk_vector_session(&session);

  // D6 reply: 2A D6 key_state nonce[8] crc_ok.
  uint8_t exchange[12] = {0x2a, 0xd6, 0x01, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x78, 0x01};
  uint8_t key_state = 0, crc_ok = 0;
  TEST_ASSERT_TRUE(byd_dk_parse_exchange(&session, exchange, sizeof(exchange), &key_state, &crc_ok));
  TEST_ASSERT_EQUAL_UINT8(1, key_state);
  TEST_ASSERT_EQUAL_UINT8(1, crc_ok);
  expect_hex(session.iv, 16, "11223344556677788899aabbccddeeff");
  TEST_ASSERT_FALSE(byd_dk_parse_exchange(&session, exchange, 11, &key_state, &crc_ok));
  exchange[0] = 0x2b;
  TEST_ASSERT_FALSE(byd_dk_parse_exchange(&session, exchange, sizeof(exchange), &key_state, &crc_ok));
  exchange[0] = 0x2a;
  exchange[1] = 0xd8;
  TEST_ASSERT_FALSE(byd_dk_parse_exchange(&session, exchange, sizeof(exchange), &key_state, &crc_ok));

  // D8 auth reply.
  uint8_t auth[3] = {0x2b, 0xd8, 0x01};
  uint8_t result = 0xee;
  TEST_ASSERT_TRUE(byd_dk_parse_auth(auth, sizeof(auth), &result));
  TEST_ASSERT_EQUAL_UINT8(1, result);
  auth[2] = 0;
  TEST_ASSERT_TRUE(byd_dk_parse_auth(auth, sizeof(auth), &result));
  TEST_ASSERT_EQUAL_UINT8(0, result);
  TEST_ASSERT_FALSE(byd_dk_parse_auth(auth, 2, &result));
  auth[0] = 0x2a;
  TEST_ASSERT_FALSE(byd_dk_parse_auth(auth, sizeof(auth), &result));
  auth[0] = 0x2b;
  auth[1] = 0xd6;
  TEST_ASSERT_FALSE(byd_dk_parse_auth(auth, sizeof(auth), &result));

  // E5 ack reply.
  uint8_t ack[4] = {0x24, 0xe5, 0x07, 0x01};
  TEST_ASSERT_TRUE(byd_dk_parse_ack(ack, sizeof(ack), 0x07, &result));
  TEST_ASSERT_EQUAL_UINT8(1, result);
  TEST_ASSERT_FALSE(byd_dk_parse_ack(ack, sizeof(ack), 0x05, &result));
  TEST_ASSERT_FALSE(byd_dk_parse_ack(ack, 3, 0x07, &result));
  ack[1] = 0xe4;
  TEST_ASSERT_FALSE(byd_dk_parse_ack(ack, sizeof(ack), 0x07, &result));

  // Stream reassembly.
  uint8_t payload[15] = {0x24, 0xe5, 0x07, 0x01};
  for (size_t i = 4; i < 15; ++i) payload[i] = (uint8_t)(0xb0 + i);
  uint8_t frame[BYD_FRAME_LEN];
  build_dk_inbound(frame, 0xb5, 0x5b, payload);
  uint8_t expected_payload[BYD_DK_PAYLOAD_LEN];
  memcpy(expected_payload, payload, 15);
  expected_payload[15] = frame[17];

  const size_t chunks[] = {1, 2, 5, 20};
  for (size_t chunk : chunks) {
    byd_dk_reassembler_t rx = {};
    DkCapture cap = {};
    byd_dk_rx_reset(&rx);
    for (size_t off = 0; off < sizeof(frame); off += chunk) {
      size_t n = sizeof(frame) - off < chunk ? sizeof(frame) - off : chunk;
      byd_dk_feed(&rx, frame + off, n, dk_capture, &cap);
    }
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_payload, cap.last, BYD_DK_PAYLOAD_LEN);
  }

  // 0xA5 0x5A header.
  build_dk_inbound(frame, 0xa5, 0x5a, payload);
  expected_payload[15] = frame[17];
  {
    byd_dk_reassembler_t rx = {};
    DkCapture cap = {};
    byd_dk_feed(&rx, frame, sizeof(frame), dk_capture, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected_payload, cap.last, BYD_DK_PAYLOAD_LEN);
  }

  // Garbage prefix and corrupted frames.
  uint8_t noisy[4 + BYD_FRAME_LEN] = {0x00, 0xff, 0xaa, 0x55};
  memcpy(noisy + 4, frame, BYD_FRAME_LEN);
  {
    byd_dk_reassembler_t rx = {};
    DkCapture cap = {};
    byd_dk_feed(&rx, noisy, sizeof(noisy), dk_capture, &cap);
    TEST_ASSERT_EQUAL_INT(1, cap.count);
  }
  build_dk_inbound(frame, 0xb5, 0x5b, payload);
  frame[17] ^= 0x80;
  {
    byd_dk_reassembler_t rx = {};
    DkCapture cap = {};
    byd_dk_feed(&rx, frame, sizeof(frame), dk_capture, &cap);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
  }
  build_dk_inbound(frame, 0xb5, 0x5b, payload);
  frame[19] = 0x00;
  {
    byd_dk_reassembler_t rx = {};
    DkCapture cap = {};
    byd_dk_feed(&rx, frame, sizeof(frame), dk_capture, &cap);
    TEST_ASSERT_EQUAL_INT(0, cap.count);
  }
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_crc_vectors);
  RUN_TEST(test_host_crypto_reference_vectors);
  RUN_TEST(test_legacy_seed_and_transform_vectors);
  RUN_TEST(test_legacy_frame_vectors);
  RUN_TEST(test_legacy_reassembler_and_parsers);
  RUN_TEST(test_dk_derive_and_frames);
  RUN_TEST(test_dk_parsers_and_reassembler);
  return UNITY_END();
}
