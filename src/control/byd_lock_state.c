#include "byd_lock_state.h"

#include <string.h>

void byd_lock_state_reset(byd_lock_tracker_t *s, uintptr_t link, int64_t auth_at)
{
  if (!s) return;
  memset(s, 0, sizeof(*s));
  s->view.link = link;
  s->view.connected = link != 0;
  s->view.auth_at = auth_at;
  s->view.lock = BYD_LOCK_STATE_UNKNOWN;
}

void byd_lock_state_end(byd_lock_tracker_t *s, uintptr_t link)
{
  if (!s) return;
  if (s->view.link == link) s->view.connected = false;
}

void byd_lock_state_after(byd_lock_tracker_t *s, uintptr_t link, int64_t boundary)
{
  if (!s || s->view.link != link || !s->view.connected) return;
  if (s->view.received_at <= boundary) {
    s->view.received_at = 0;
    s->view.lock = BYD_LOCK_STATE_UNKNOWN;
  }
  if (s->view.previous_at <= boundary) s->view.previous_at = 0;
}

bool byd_lock_state_feed(byd_lock_tracker_t *s, uintptr_t link, const uint8_t *data, size_t len,
                         int64_t now)
{
  int value = BYD_LOCK_STATE_UNKNOWN;
  if (!s || !byd_lock_report_decode(data, len, &value)) return false;
  byd_lock_view_t *v = &s->view;
  if (v->connected && v->link == link && now >= v->auth_at && now >= v->received_at) {
    s->frames++;
    if (value != BYD_LOCK_STATE_UNLOCKED) v->last_not_unlocked_at = now;
    if (value == BYD_LOCK_STATE_UNKNOWN) s->ignored++;
    if (value < 0 || v->lock != value || now - v->received_at > BYD_LOCK_PAIR_MS) {
      v->previous_at = 0;
    } else if (now - v->received_at >= BYD_LOCK_STABLE_MS) {
      v->previous_at = v->received_at;
    }
    v->received_at = now;
    v->lock = value;
  }
  return true;
}

void byd_lock_state_submitted(byd_lock_tracker_t *s, uintptr_t link, bool written)
{
  if (!s || s->view.link != link || !s->view.connected) return;
  if (written) {
    s->subscriptions++;
  } else {
    s->write_failures++;
  }
}

byd_lock_verdict_t byd_lock_state_verdict(const byd_lock_tracker_t *s, uintptr_t link,
                                          bool expect_lock, int64_t after, int64_t now)
{
  if (!s) return BYD_VERDICT_UNVERIFIED;
  byd_report_verdict_t v = byd_lock_report_verdict(&s->view, link, expect_lock, after, now);
  if (v == BYD_REPORT_VERDICT_MATCH) return BYD_VERDICT_MATCH;
  if (v == BYD_REPORT_VERDICT_OPPOSITE) return BYD_VERDICT_OPPOSITE;
  return BYD_VERDICT_UNVERIFIED;
}
