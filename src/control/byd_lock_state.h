#pragma once

// Per-session lock observation store (mirrors firmware ble_vehicle.c).
// Collects 0x32 reports for the current connection, applies the
// authentication / receipt boundaries and computes the stability / verdict
// used by lock-state verification and read-only requests.

#include "byd_session_common.h"
#include "protocol/byd_lock_report.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  byd_lock_view_t view;
  uint16_t frames;
  uint16_t ignored;
  uint16_t subscriptions;
  uint16_t write_failures;
} byd_lock_tracker_t;

// Connects the view to a new session at authentication completion.
void byd_lock_state_reset(byd_lock_tracker_t *s, uintptr_t link, int64_t auth_at);

// Marks the view disconnected (link closed / lost).
void byd_lock_state_end(byd_lock_tracker_t *s, uintptr_t link);

// Reused-session boundary: observations at or before `boundary` are dropped.
void byd_lock_state_after(byd_lock_tracker_t *s, uintptr_t link, int64_t boundary);

// Feeds one notification. Returns true when the payload was a valid 15-byte
// 0x32 lock report (whether or not it was countable).
bool byd_lock_state_feed(byd_lock_tracker_t *s, uintptr_t link, const uint8_t *data, size_t len,
                         int64_t now);

// Records a lock-subscription write attempt (accepted or failed).
void byd_lock_state_submitted(byd_lock_tracker_t *s, uintptr_t link, bool written);

// Verdict for a lock/unlock command; requires `expect_lock` to match the
// stable observation. Mirrors byd_lock_report_verdict for the stored view.
byd_lock_verdict_t byd_lock_state_verdict(const byd_lock_tracker_t *s, uintptr_t link,
                                          bool expect_lock, int64_t after, int64_t now);

// Maps protocol lock values (BYD_LOCK_STATE_*) to the public enum.
static inline byd_lock_state_t byd_lock_public_state(int value)
{
  if (value == 1) return BYD_LOCK_LOCKED;
  if (value == 0) return BYD_LOCK_UNLOCKED;
  return BYD_LOCK_UNKNOWN;
}

#ifdef __cplusplus
}
#endif
