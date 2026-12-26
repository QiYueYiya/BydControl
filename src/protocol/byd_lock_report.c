#include "byd_lock_report.h"

static int decode_lock(const uint8_t *p)
{
  // All-zero sleep data can look like an otherwise valid locked report.
  if (p[1] == 0x3f || p[1] == 0x01 || p[1] == 0xff) return BYD_LOCK_STATE_UNKNOWN;
  bool empty = true;
  for (size_t i = 1; i < 15; ++i) empty = empty && p[i] == 0;
  if (empty) return BYD_LOCK_STATE_UNKNOWN;
  if (p[2] == 0x00 || p[2] == 0x10) return BYD_LOCK_STATE_LOCKED;
  if (p[2] == 0x0f) return BYD_LOCK_STATE_UNLOCKED;
  // 0xff may be a missing field even on cars which use it for unlock.
  return BYD_LOCK_STATE_UNKNOWN;
}

bool byd_lock_report_decode(const uint8_t *data, size_t len, int *state)
{
  if (!data || len != BYD_LOCK_REPORT_LEN || data[0] != BYD_CAR_LOCK) return false;
  if (state) *state = decode_lock(data);
  return true;
}

bool byd_lock_report_stable(const byd_lock_view_t *v, int64_t after, int64_t now)
{
  return v->link && v->lock != BYD_LOCK_STATE_UNKNOWN && v->received_at <= now &&
         now - v->received_at <= BYD_LOCK_FRESH_MS &&
         v->previous_at > after && v->previous_at >= v->auth_at &&
         v->received_at - v->previous_at >= BYD_LOCK_STABLE_MS &&
         v->received_at - v->previous_at <= BYD_LOCK_PAIR_MS;
}

byd_report_verdict_t byd_lock_report_verdict(const byd_lock_view_t *v, uintptr_t link,
                                             bool expect_lock, int64_t after, int64_t now)
{
  if (!link || v->link != link || !v->connected || after < v->auth_at ||
      !byd_lock_report_stable(v, after, now) || now - v->received_at > BYD_LOCK_PAIR_MS) {
    return BYD_REPORT_VERDICT_UNVERIFIED;
  }
  return v->lock == (expect_lock ? BYD_LOCK_STATE_LOCKED : BYD_LOCK_STATE_UNLOCKED)
             ? BYD_REPORT_VERDICT_MATCH
             : BYD_REPORT_VERDICT_OPPOSITE;
}
