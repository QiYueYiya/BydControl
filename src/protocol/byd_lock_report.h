#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "byd_config.h"

// BydControl lock report protocol layer.
//
// Decodes 0x32 lock state notifications and evaluates the observation
// stability/verdict rules. Pure functions only; observation storage lives in
// the control layer.

#ifdef __cplusplus
extern "C" {
#endif

enum {
  BYD_CAR_LOCK = 0x32,
  BYD_LOCK_STATE_UNKNOWN = -1,
  BYD_LOCK_STATE_UNLOCKED = 0,
  BYD_LOCK_STATE_LOCKED = 1,
};

// Snapshot of one connection's lock observations (mirrors firmware car_view_t).
typedef struct {
  uintptr_t link;
  bool connected;
  int lock;
  int64_t auth_at;
  int64_t received_at;
  int64_t previous_at;
  // Timestamp of the latest valid report whose value was not "unlocked"
  // (locked or unknown). A 0x41 retry requires this to stay at or before
  // the rejection so nothing contradicts "still unlocked" during the wait.
  int64_t last_not_unlocked_at;
} byd_lock_view_t;

typedef enum {
  BYD_REPORT_VERDICT_UNVERIFIED = 0,
  BYD_REPORT_VERDICT_MATCH,
  BYD_REPORT_VERDICT_OPPOSITE,
} byd_report_verdict_t;

// Returns false when data is not a 15-byte 0x32 report. Otherwise writes the
// decoded state (locked/unlocked/unknown) to *state.
bool byd_lock_report_decode(const uint8_t *data, size_t len, int *state);

// Stability: fresh within BYD_LOCK_FRESH_MS, two same-value observations at
// least BYD_LOCK_STABLE_MS and at most BYD_LOCK_PAIR_MS apart, the pair starts
// after `after` and after authentication.
bool byd_lock_report_stable(const byd_lock_view_t *view, int64_t after, int64_t now);

// Verdict for a lock/unlock command issued on `link`: requires the view to
// belong to that connected link, the observation pair to be stable, and the
// latest report to be recent relative to the receipt time `after`.
byd_report_verdict_t byd_lock_report_verdict(const byd_lock_view_t *view, uintptr_t link,
                                             bool expect_lock, int64_t after, int64_t now);

#ifdef __cplusplus
}
#endif
