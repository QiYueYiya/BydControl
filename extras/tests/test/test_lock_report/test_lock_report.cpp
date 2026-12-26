#include <unity.h>

#include <stdint.h>
#include <string.h>

#include "protocol/byd_lock_report.h"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

static void make_report(uint8_t report[BYD_LOCK_REPORT_LEN], uint8_t b1, uint8_t b2) {
  memset(report, 0x55, BYD_LOCK_REPORT_LEN);
  report[0] = BYD_CAR_LOCK;
  report[1] = b1;
  report[2] = b2;
}

static void test_decode_locked_and_unlocked(void) {
  uint8_t report[BYD_LOCK_REPORT_LEN];
  int state = 99;

  make_report(report, 0x00, 0x00);
  TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), &state));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_STATE_LOCKED, state);

  make_report(report, 0x00, 0x10);
  TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), &state));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_STATE_LOCKED, state);

  make_report(report, 0x00, 0x0f);
  TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), &state));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_STATE_UNLOCKED, state);

  // Null state output is allowed.
  TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), NULL));
}

static void test_decode_unknown_patterns(void) {
  uint8_t report[BYD_LOCK_REPORT_LEN];
  int state = 99;

  // Sleep/placeholder headers override an otherwise locked-looking value.
  const uint8_t placeholders[] = {0x3f, 0x01, 0xff};
  for (uint8_t b1 : placeholders) {
    make_report(report, b1, 0x00);
    TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), &state));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_STATE_UNKNOWN, state);
  }

  // All-zero data after the opcode must not look like a locked report.
  make_report(report, 0x00, 0x00);
  memset(report + 1, 0, BYD_LOCK_REPORT_LEN - 1);
  TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), &state));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_STATE_UNKNOWN, state);

  // Missing field and unsupported values.
  const uint8_t unsupported[] = {0x01, 0x02, 0x0e, 0x11, 0x55, 0xff};
  for (uint8_t b2 : unsupported) {
    make_report(report, 0x00, b2);
    report[3] = 0x11;  // non-empty payload
    TEST_ASSERT_TRUE(byd_lock_report_decode(report, sizeof(report), &state));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_STATE_UNKNOWN, state);
  }
}

static void test_decode_rejects_non_reports(void) {
  uint8_t report[BYD_LOCK_REPORT_LEN];
  int state = 99;
  make_report(report, 0x00, 0x00);

  TEST_ASSERT_FALSE(byd_lock_report_decode(report, sizeof(report) - 1, &state));
  TEST_ASSERT_FALSE(byd_lock_report_decode(report, sizeof(report) + 1, &state));
  TEST_ASSERT_FALSE(byd_lock_report_decode(NULL, sizeof(report), &state));
  report[0] = 0x33;
  TEST_ASSERT_FALSE(byd_lock_report_decode(report, sizeof(report), &state));
  TEST_ASSERT_EQUAL_INT(99, state);
}

// Two same-value observations after the receipt boundary `after`.
static byd_lock_view_t base_view(void) {
  byd_lock_view_t v = {};
  v.link = 7;
  v.connected = true;
  v.lock = BYD_LOCK_STATE_LOCKED;
  v.auth_at = 1000;
  v.previous_at = 1250;
  v.received_at = 1400;
  return v;
}

static void test_stability_window(void) {
  byd_lock_view_t v = base_view();
  const int64_t after = 1200;
  const int64_t now = 1500;
  TEST_ASSERT_TRUE(byd_lock_report_stable(&v, after, now));

  // Exact boundary: fresh at 5000 ms, stale at 5001 ms.
  TEST_ASSERT_TRUE(byd_lock_report_stable(&v, after, v.received_at + BYD_LOCK_FRESH_MS));
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, after, v.received_at + BYD_LOCK_FRESH_MS + 1));

  // received_at in the future is not a valid observation.
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, after, v.received_at - 1));

  // Pair gap must be within [100, 1600].
  v.previous_at = 1301;  // gap 99
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, after, now));
  v.previous_at = 1300;  // gap 100
  TEST_ASSERT_TRUE(byd_lock_report_stable(&v, after, now));
  v.previous_at = 100;
  v.received_at = 1700;  // gap 1600
  v.auth_at = 0;
  TEST_ASSERT_TRUE(byd_lock_report_stable(&v, 0, 2000));
  v.previous_at = 99;
  v.received_at = 1700;  // gap 1601
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, 0, 2000));

  // Pair must start after the receipt boundary.
  v = base_view();
  v.previous_at = 1200;
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, 1200, now));
  TEST_ASSERT_TRUE(byd_lock_report_stable(&v, 1199, now));

  // Pair must start at or after authentication.
  v = base_view();
  v.previous_at = 1250;
  v.auth_at = 1251;
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, after, now));
  v.auth_at = 1250;
  TEST_ASSERT_TRUE(byd_lock_report_stable(&v, after, now));

  // Unknown lock value or missing link never counts.
  v = base_view();
  v.lock = BYD_LOCK_STATE_UNKNOWN;
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, after, now));
  v = base_view();
  v.link = 0;
  TEST_ASSERT_FALSE(byd_lock_report_stable(&v, after, now));
}

static void test_verdict_match_opposite_unverified(void) {
  byd_lock_view_t v = base_view();
  const int64_t after = 1200;  // receipt time
  const int64_t now = 1500;

  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_MATCH, byd_lock_report_verdict(&v, 7, true, after, now));
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_OPPOSITE, byd_lock_report_verdict(&v, 7, false, after, now));

  v.lock = BYD_LOCK_STATE_UNLOCKED;
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_MATCH, byd_lock_report_verdict(&v, 7, false, after, now));
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_OPPOSITE, byd_lock_report_verdict(&v, 7, true, after, now));

  // Wrong link, missing link or disconnected view is unverified.
  v = base_view();
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED, byd_lock_report_verdict(&v, 8, true, after, now));
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED, byd_lock_report_verdict(&v, 0, true, after, now));
  v.connected = false;
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED, byd_lock_report_verdict(&v, 7, true, after, now));

  // Receipt before authentication is invalid.
  v = base_view();
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED, byd_lock_report_verdict(&v, 7, true, 999, now));

  // The latest report must be recent relative to the receipt time: age is
  // checked against BYD_LOCK_PAIR_MS (1600), tighter than the 5000 ms fresh window.
  v = base_view();
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_MATCH,
                        byd_lock_report_verdict(&v, 7, true, after, v.received_at + BYD_LOCK_PAIR_MS));
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED,
                        byd_lock_report_verdict(&v, 7, true, after, v.received_at + BYD_LOCK_PAIR_MS + 1));

  // Observations whose pair started before the receipt boundary (reused
  // connection) do not count.
  v = base_view();
  v.previous_at = 1150;
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED, byd_lock_report_verdict(&v, 7, true, after, now));

  // Unstable pair is unverified even if the direction matches.
  v = base_view();
  v.previous_at = 1390;
  TEST_ASSERT_EQUAL_INT(BYD_REPORT_VERDICT_UNVERIFIED, byd_lock_report_verdict(&v, 7, true, after, now));
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_decode_locked_and_unlocked);
  RUN_TEST(test_decode_unknown_patterns);
  RUN_TEST(test_decode_rejects_non_reports);
  RUN_TEST(test_stability_window);
  RUN_TEST(test_verdict_match_opposite_unverified);
  return UNITY_END();
}
