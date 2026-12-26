#include <unity.h>

#include <stdint.h>
#include <string.h>

#include "byd_config.h"
#include "byd_types.h"
#include "mock_byd_link.h"
#include "port/BydLink.h"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

static void test_session_timing_matches_firmware(void) {
  TEST_ASSERT_EQUAL_INT(15000, BYD_SESSION_MS);
  TEST_ASSERT_EQUAL_INT(250, BYD_CLOSE_RESERVE_MS);
  TEST_ASSERT_EQUAL_INT(2400, BYD_CLOSE_MAX_MS);
  TEST_ASSERT_EQUAL_INT(6000, BYD_CONNECT_MS);
  TEST_ASSERT_EQUAL_INT(6000, BYD_DISCOVER_MS);
  TEST_ASSERT_EQUAL_INT(2500, BYD_REPLY_MS);
  TEST_ASSERT_EQUAL_INT(250, BYD_HOST_WRITE_MS);
}

static void test_legacy_and_dk_pacing_matches_firmware(void) {
  TEST_ASSERT_EQUAL_INT(2, BYD_LEGACY_WAKE_COUNT);
  TEST_ASSERT_EQUAL_INT(200, BYD_LEGACY_WAKE_GAP_MS);
  TEST_ASSERT_EQUAL_INT(60, BYD_LEGACY_STEP_GAP_MS);
  TEST_ASSERT_EQUAL_INT(40, BYD_LEGACY_GUARD_MS);

  TEST_ASSERT_EQUAL_INT(200, BYD_DK_WAKE_GAP_MS);
  TEST_ASSERT_EQUAL_INT(180, BYD_DK_AUTH_GAP_MS);
  TEST_ASSERT_EQUAL_INT(5000, BYD_DK_D6_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_INT(5000, BYD_DK_D8_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_INT(3000, BYD_DK_CTRL_ACK_MS);
}

static void test_lock_and_sequence_policy_matches_firmware(void) {
  TEST_ASSERT_EQUAL_INT(5000, BYD_LOCK_FRESH_MS);
  TEST_ASSERT_EQUAL_INT(100, BYD_LOCK_STABLE_MS);
  TEST_ASSERT_EQUAL_INT(1600, BYD_LOCK_PAIR_MS);
  TEST_ASSERT_EQUAL_INT(3200, BYD_LOCK_VERIFY_MS);
  TEST_ASSERT_EQUAL_INT(65, BYD_LOCK_SUBSCRIBE_DELAY_MS);
  TEST_ASSERT_EQUAL_INT(800, BYD_LOCK_SUBSCRIBE_AFTER_AUTH_MS);
  TEST_ASSERT_EQUAL_INT(6000, BYD_LOCK_READ_DEFAULT_MS);
  TEST_ASSERT_EQUAL_INT(1000, BYD_LOCK_READ_MIN_MS);
  TEST_ASSERT_EQUAL_INT(15000, BYD_LOCK_READ_MAX_MS);

  TEST_ASSERT_EQUAL_INT(1000, BYD_LOCK_STEP_DEFAULT_MS);
  TEST_ASSERT_EQUAL_INT(0, BYD_LOCK_STEP_MIN_MS);
  TEST_ASSERT_EQUAL_INT(3000, BYD_LOCK_STEP_MAX_MS);
  TEST_ASSERT_EQUAL_INT(100, BYD_LOCK_STEP_UNIT_MS);
  TEST_ASSERT_EQUAL_INT(0x41, BYD_LOCK_REJECT_CODE_41);
  TEST_ASSERT_EQUAL_INT(1000, BYD_LOCK_RETRY_41_MIN_MS);
  TEST_ASSERT_EQUAL_INT(1, BYD_RETRY_COUNT);
  TEST_ASSERT_EQUAL_INT(250, BYD_RETRY_DELAY_MS);
  TEST_ASSERT_EQUAL_INT(4000, BYD_RETRY_MIN_BUDGET_MS);
}

static void test_buffer_sizes(void) {
  TEST_ASSERT_EQUAL_INT(4, BYD_QUEUE_DEPTH);
  TEST_ASSERT_EQUAL_INT(8, BYD_LINK_EVENT_DEPTH);
  TEST_ASSERT_EQUAL_INT(8, BYD_NOTIFY_SLOTS);
  TEST_ASSERT_EQUAL_INT(64, BYD_NOTIFY_SLOT_LEN);
  TEST_ASSERT_EQUAL_INT(6, BYD_MAC_LEN);
  TEST_ASSERT_EQUAL_INT(11, BYD_LEGACY_UID_LEN);
  TEST_ASSERT_EQUAL_INT(14, BYD_LEGACY_PWD_LEN);
  TEST_ASSERT_EQUAL_INT(32, BYD_DK_MAX_LEN);
  TEST_ASSERT_EQUAL_INT(20, BYD_FRAME_LEN);
  TEST_ASSERT_EQUAL_INT(15, BYD_LEGACY_REPLY_LEN);
  TEST_ASSERT_EQUAL_INT(16, BYD_DK_PAYLOAD_LEN);
  TEST_ASSERT_EQUAL_INT(15, BYD_LOCK_REPORT_LEN);
}

static void test_mock_link_records_commands(void) {
  MockBydLink link;
  TEST_ASSERT_TRUE(link.begin());
  TEST_ASSERT_TRUE(link.begun);
  TEST_ASSERT_EQUAL_INT(1, link.begin_calls);

  const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  link.requestConnect(mac, 1, 123456);
  TEST_ASSERT_EQUAL_INT(1, (int)link.connect_calls.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(mac, link.connect_calls[0].mac, 6);
  TEST_ASSERT_EQUAL_UINT8(1, link.connect_calls[0].addr_type);
  TEST_ASSERT_TRUE(link.connect_calls[0].deadline_ms == 123456);

  BydGattProfile profile = {};
  profile.has_fallback = true;
  profile.fallback_service = 0x3008;
  link.requestDiscover(profile, 200000);
  TEST_ASSERT_EQUAL_INT(1, (int)link.discover_calls.size());
  TEST_ASSERT_TRUE(link.discover_calls[0].profile.has_fallback);
  TEST_ASSERT_EQUAL_INT(0x3008, link.discover_calls[0].profile.fallback_service);

  link.requestSubscribe(0x0025, 300000);
  TEST_ASSERT_EQUAL_INT(1, (int)link.subscribe_calls.size());
  TEST_ASSERT_EQUAL_INT(0x0025, link.subscribe_calls[0].cccd_handle);

  const uint8_t frame[20] = {1, 2, 3, 4, 5};
  link.requestWrite(0x0012, frame, sizeof(frame), 400000);
  TEST_ASSERT_EQUAL_INT(1, (int)link.write_calls.size());
  TEST_ASSERT_EQUAL_UINT16(0x0012, link.write_calls[0].tx_handle);
  TEST_ASSERT_EQUAL_INT(20, (int)link.write_calls[0].data.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(frame, link.write_calls[0].data.data(), sizeof(frame));

  link.requestDisconnect(500000);
  TEST_ASSERT_EQUAL_INT(1, link.disconnect_call_count);
  TEST_ASSERT_TRUE(link.last_disconnect_deadline_ms == 500000);
}

static void test_mock_link_event_and_notification_round_trip(void) {
  MockBydLink link;
  BydLinkEvent event = {};

  TEST_ASSERT_FALSE(link.pollEvent(&event));
  TEST_ASSERT_FALSE(link.linkUp());

  link.emitLinkUp(1, 1000);
  TEST_ASSERT_TRUE(link.linkUp());
  TEST_ASSERT_TRUE(link.pollEvent(&event));
  TEST_ASSERT_TRUE(event.type == BydLinkEventType::LinkUp);
  TEST_ASSERT_EQUAL_INT(BYD_LINK_OK, event.status);
  TEST_ASSERT_EQUAL_UINT8(1, event.conn);
  TEST_ASSERT_TRUE(event.at_ms == 1000);
  TEST_ASSERT_FALSE(link.pollEvent(&event));

  link.emitDiscovered(1, 0x0012, 0x0015, 0x0017, 1100);
  TEST_ASSERT_TRUE(link.pollEvent(&event));
  TEST_ASSERT_TRUE(event.type == BydLinkEventType::Discovered);
  TEST_ASSERT_EQUAL_UINT16(0x0012, event.tx_handle);
  TEST_ASSERT_EQUAL_UINT16(0x0015, event.rx_handle);
  TEST_ASSERT_EQUAL_UINT16(0x0017, event.cccd_handle);

  link.emitWriteDone(BYD_LINK_ERR_TIMEOUT, true, 1200);
  TEST_ASSERT_TRUE(link.pollEvent(&event));
  TEST_ASSERT_TRUE(event.type == BydLinkEventType::WriteDone);
  TEST_ASSERT_EQUAL_INT(BYD_LINK_ERR_TIMEOUT, event.status);
  TEST_ASSERT_TRUE(event.may_have_sent);

  link.emitLinkDown(BYD_LINK_ERR_NOT_CONNECTED, 1300);
  TEST_ASSERT_FALSE(link.linkUp());

  uint8_t chunk[4] = {0x24, 0xE5, 0x07, 0x01};
  link.pushNotification(chunk, sizeof(chunk));
  uint8_t small[2] = {};
  size_t len = 0;
  TEST_ASSERT_FALSE(link.pollNotification(small, sizeof(small), &len));
  uint8_t buffer[BYD_NOTIFY_SLOT_LEN] = {};
  TEST_ASSERT_TRUE(link.pollNotification(buffer, sizeof(buffer), &len));
  TEST_ASSERT_EQUAL_INT(4, (int)len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(chunk, buffer, sizeof(chunk));
  TEST_ASSERT_FALSE(link.pollNotification(buffer, sizeof(buffer), &len));
}

static void test_command_codes_include_open_trunk(void) {
  TEST_ASSERT_EQUAL_UINT8(0x06, BYD_CMD_OPEN_TRUNK);
  TEST_ASSERT_TRUE(byd_command_is_trunk(BYD_CMD_OPEN_TRUNK));
  TEST_ASSERT_TRUE(byd_command_is_valid(BYD_CMD_OPEN_TRUNK));
  TEST_ASSERT_TRUE(byd_command_is_extra(BYD_CMD_OPEN_TRUNK));
  TEST_ASSERT_FALSE(byd_command_is_trunk(BYD_CMD_AC_ON));
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_session_timing_matches_firmware);
  RUN_TEST(test_legacy_and_dk_pacing_matches_firmware);
  RUN_TEST(test_lock_and_sequence_policy_matches_firmware);
  RUN_TEST(test_buffer_sizes);
  RUN_TEST(test_mock_link_records_commands);
  RUN_TEST(test_mock_link_event_and_notification_round_trip);
  RUN_TEST(test_command_codes_include_open_trunk);
  return UNITY_END();
}
