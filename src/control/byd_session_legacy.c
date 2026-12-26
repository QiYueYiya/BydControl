#include "byd_session_legacy.h"

#include <string.h>

#include "port/byd_port.h"

// Canonical (big-endian, UUID string order) GATT layout of Legacy vehicles.
// Mirrors the NimBLE little-endian arrays in the reference firmware.
static const uint8_t legacy_service_uuid[16] = {
    0x42, 0x59, 0x44, 0x20, 0x41, 0x55, 0x54, 0x4f,
    0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e,
};
static const uint8_t legacy_tx_uuid[16] = {
    0x42, 0x59, 0x00, 0x02, 0x41, 0x55, 0x54, 0x4f,
    0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e,
};
static const uint8_t legacy_rx_uuid[16] = {
    0x42, 0x59, 0x00, 0x03, 0x41, 0x55, 0x54, 0x4f,
    0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e,
};

static byd_gatt_profile_t legacy_profile(void)
{
  byd_gatt_profile_t p;
  memset(&p, 0, sizeof(p));
  memcpy(p.service_uuid, legacy_service_uuid, sizeof(p.service_uuid));
  p.has_fallback = true;
  p.fallback_service = 0x3008;
  memcpy(p.tx_uuid, legacy_tx_uuid, sizeof(p.tx_uuid));
  memcpy(p.rx_uuid, legacy_rx_uuid, sizeof(p.rx_uuid));
  return p;
}

static void legacy_payload_cb(const uint8_t payload[BYD_LEGACY_REPLY_LEN], void *arg)
{
  byd_session_legacy_t *s = (byd_session_legacy_t *)arg;
  // 0x32 lock reports are consumed by the lock view, never queued as replies.
  if (byd_lock_state_feed(&s->lock, s->link_id, payload, BYD_LEGACY_REPLY_LEN, s->rx_now_ms)) return;
  byd_reply_ring_push(&s->replies, payload, BYD_LEGACY_REPLY_LEN, s->rx_now_ms);
}

static bool conn_matches(const byd_session_legacy_t *s, const byd_link_event_t *event)
{
  return event->conn == 0 || s->conn == 0 || event->conn == s->conn;
}

void byd_session_legacy_init_plan(byd_session_legacy_t *s, const byd_legacy_key_t *key,
                                  const byd_session_plan_t *plan, int64_t now_ms,
                                  int64_t task_deadline_ms)
{
  (void)now_ms;
  memset(s, 0, sizeof(*s));
  if (key) {
    s->key = *key;
    if (!byd_legacy_pwd_decode(key->pwd, s->pwd14)) memset(s->pwd14, 0, sizeof(s->pwd14));
  }
  if (plan) {
    s->cmd = plan->cmd;
    s->plan_pre = plan->pre_cmd;
    s->plan_post = plan->post_cmd;
    s->lock_step_ms = plan->lock_step_ms;
    s->retry_41_enabled = plan->retry_lock_41;
    s->ac_gate = plan->ac_gate;
    s->ac_gate_ctx = plan->ac_gate_ctx;
    s->ac_gate_wait_ms = plan->ac_gate_wait_ms;
  }
  s->read_only = (s->cmd == 0);
  s->lock_info_valid = s->read_only;
  s->lock_reason = BYD_REASON_ACK_ONLY;
  s->task_deadline_ms = task_deadline_ms;
  s->work_deadline_ms = task_deadline_ms - BYD_CLOSE_RESERVE_MS;
  s->state = BYD_LEGACY_ST_CONNECT;
  s->result = BYD_RESULT_FAIL_BEFORE_TX;
  s->reason = BYD_REASON_UNKNOWN;
  s->pending_result = BYD_RESULT_FAIL_BEFORE_TX;
  s->pending_reason = BYD_REASON_UNKNOWN;
  s->ac_result = BYD_RESULT_OK;
  s->counter = 1;
  s->cache_key.family = BYD_KEY_LEGACY;
  s->cache_key.addr_type = s->key.addr_type;
  memcpy(s->cache_key.mac, s->key.mac, BYD_MAC_LEN);
  byd_legacy_rx_reset(&s->rx);
  byd_reply_ring_clear(&s->replies);
}

void byd_session_legacy_init(byd_session_legacy_t *s, const byd_legacy_key_t *key, uint8_t cmd,
                             int64_t now_ms, int64_t task_deadline_ms)
{
  byd_session_plan_t plan;
  memset(&plan, 0, sizeof(plan));
  plan.cmd = cmd;
  byd_session_legacy_init_plan(s, key, &plan, now_ms, task_deadline_ms);
}

void byd_session_legacy_on_event(byd_session_legacy_t *s, const byd_link_event_t *event, int64_t now_ms)
{
  if (!s || !event || s->done) return;
  switch (event->type) {
    case BYD_LINK_EVENT_LINK_UP:
      s->ev_link_up = true;
      s->ev_link_up_status = event->status;
      s->ev_link_up_conn = event->conn;
      break;
    case BYD_LINK_EVENT_LINK_DOWN:
      s->ev_link_down = true;
      s->ev_link_down_status = event->status;
      break;
    case BYD_LINK_EVENT_DISCOVERED:
      if (conn_matches(s, event)) {
        s->ev_discovered = true;
        s->ev_discovered_status = event->status;
        s->ev_tx_handle = event->tx_handle;
        s->ev_rx_handle = event->rx_handle;
        s->ev_cccd_handle = event->cccd_handle;
      }
      break;
    case BYD_LINK_EVENT_SUBSCRIBED:
      if (conn_matches(s, event)) {
        s->ev_subscribed = true;
        s->ev_subscribed_status = event->status;
      }
      break;
    case BYD_LINK_EVENT_WRITE_DONE:
      if (s->write_pending && conn_matches(s, event)) {
        s->ev_write_done = true;
        s->ev_write_status = event->status;
        s->ev_write_may_have_sent = event->may_have_sent;
        s->ev_write_at_ms = event->at_ms > 0 ? event->at_ms : now_ms;
      }
      break;
    case BYD_LINK_EVENT_ERROR:
      s->ev_adapter_error = true;
      s->ev_adapter_status = event->status;
      break;
    default:
      break;
  }
}

void byd_session_legacy_on_rx(byd_session_legacy_t *s, const uint8_t *data, size_t len, int64_t now_ms)
{
  if (!s || !data || !len || s->done) return;
  s->rx_now_ms = now_ms;
  byd_legacy_rx_feed(&s->rx, data, len, legacy_payload_cb, s);
}

static void finish(byd_session_legacy_t *s, byd_result_t result, byd_reason_t reason, uint8_t code)
{
  if (s->read_only && !s->lock_finalized) {
    s->lock_finalized = true;
    s->lock_stable = false;
    s->lock_reason = reason;
    s->verdict = BYD_VERDICT_UNVERIFIED;
  }
  s->result = result;
  s->reason = reason;
  s->reject_code = code;
  s->state = BYD_LEGACY_ST_CLOSE;
  s->close_started = false;
  s->req_sent = false;
  s->write_pending = false;
  s->delay_armed = false;
}

static void finish_main(byd_session_legacy_t *s)
{
  finish(s, s->pending_result, s->pending_reason, s->pending_code);
}

static void finish_link_unavailable(byd_session_legacy_t *s)
{
  s->retryable = true;
  finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE, 0);
}

static void invalidate_cache(byd_session_legacy_t *s)
{
  byd_gatt_cache_drop(s->gatt_cache, &s->cache_key);
  s->cached = false;
}

static void subscribe_failed(byd_session_legacy_t *s)
{
  invalidate_cache(s);
  s->retryable = true;
  finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_SUBSCRIBE_FAILED, 0);
}

static void start_step(byd_session_legacy_t *s, uint8_t step)
{
  s->step = step;
  if (step == BYD_STEP_PRE) {
    s->step_cmd = s->plan_pre;
  } else if (step == BYD_STEP_POST) {
    s->step_cmd = s->plan_post;
  } else {
    s->step_cmd = s->cmd;
  }
}

static void init_lock_observation(byd_session_legacy_t *s, int64_t now_ms)
{
  if (s->auth_ready) return;
  s->auth_ready = true;
  s->auth_at_ms = now_ms;
  s->link_id = (uintptr_t)s->conn + 1u;
  byd_lock_state_reset(&s->lock, s->link_id, now_ms);
}

static void begin_verify(byd_session_legacy_t *s, int64_t now_ms, int64_t ack_ms,
                         byd_result_t result, byd_reason_t reason, uint8_t code)
{
  s->pending_result = result;
  s->pending_reason = reason;
  s->pending_code = code;
  s->verify_after_ms = ack_ms;
  s->verify_limit_ms = byd_deadline_min(s->work_deadline_ms, now_ms + BYD_LOCK_VERIFY_MS);
  s->verify_delay_until_ms = now_ms + BYD_LOCK_SUBSCRIBE_DELAY_MS;
  s->lock_info_valid = true;
  s->lock_finalized = false;
  s->verdict = BYD_VERDICT_UNVERIFIED;
  byd_lock_state_after(&s->lock, s->link_id, ack_ms);
  s->state = BYD_LEGACY_ST_VERIFY_DELAY;
}

static void enter_sequence_wait(byd_session_legacy_t *s, uint8_t next_step, int64_t now_ms)
{
  s->seq_next_step = next_step;
  s->seq_wait_until_ms = now_ms + s->lock_step_ms;
  s->state = BYD_LEGACY_ST_SEQUENCE_WAIT;
}

static void clear_link_failure(byd_session_legacy_t *s)
{
  s->ev_link_down = false;
  s->ev_adapter_error = false;
}

static void after_pre_step(byd_session_legacy_t *s, const byd_link_ops_t *link,
                           byd_result_t result, byd_reason_t reason, uint8_t code,
                           int64_t now_ms)
{
  if (s->cancel_after_tx) {
    finish(s, BYD_RESULT_CANCELLED, BYD_REASON_CANCELLED, 0);
    return;
  }
  if (result == BYD_RESULT_CANCELLED) {
    finish(s, result, reason, code);
    return;
  }
  if (s->ev_link_down || s->ev_adapter_error ||
      (link->link_up && !link->link_up(link->ctx)) ||
      (result == BYD_RESULT_FAIL_BEFORE_TX && reason == BYD_REASON_LINK_UNAVAILABLE)) {
    clear_link_failure(s);
    finish_link_unavailable(s);
    return;
  }
  if (now_ms + s->lock_step_ms >= s->work_deadline_ms) {
    finish_link_unavailable(s);
    return;
  }
  start_step(s, BYD_STEP_PRIMARY);
  enter_sequence_wait(s, BYD_STEP_PRIMARY, now_ms);
}

static void complete_primary(byd_session_legacy_t *s, const byd_link_ops_t *link, int64_t now_ms)
{
  if (s->plan_post && s->pending_result == BYD_RESULT_OK &&
      s->pending_reason != BYD_REASON_STATUS_MISMATCH && !s->cancel_after_tx &&
      !s->ev_link_down && !s->ev_adapter_error &&
      !(link->link_up && !link->link_up(link->ctx)) &&
      now_ms + s->lock_step_ms < s->work_deadline_ms) {
    start_step(s, BYD_STEP_POST);
    if (s->step_cmd == BYD_CMD_AC_ON) {
      // Unlock follow-up is sent right away (no settle delay) unless a gate
      // asks to re-verify the phone/session conditions first.
      s->ac_attempted = true;
      s->ac_result = BYD_RESULT_FAIL_BEFORE_TX;
      if (s->ac_gate != NULL) {
        const int64_t limit = byd_deadline_min(s->work_deadline_ms - BYD_HOST_WRITE_MS,
                                               now_ms + s->ac_gate_wait_ms);
        if (limit <= now_ms) {
          s->ac_result = BYD_RESULT_CANCELLED;
          finish_main(s);
          return;
        }
        s->ac_gate_deadline_ms = limit;
        s->state = BYD_LEGACY_ST_AC_GATE;
        return;
      }
      s->state = BYD_LEGACY_ST_CONTROL_SEND;
      return;
    }
    enter_sequence_wait(s, BYD_STEP_POST, now_ms);
    return;
  }
  finish_main(s);
}

// Terminal outcome when the single 0x41 retry could not be sent: the
// original rejection stays final and no reconnect/replay is attempted.
static void finish_lock_reject_41(byd_session_legacy_t *s)
{
  s->lock_retry_active = false;
  s->lock_retry_at_ms = 0;
  s->pending_result = BYD_RESULT_REJECTED;
  s->pending_reason = BYD_REASON_ACK_REJECTED;
  s->pending_code = BYD_LOCK_REJECT_CODE_41;
  s->lock_reason = BYD_REASON_ACK_ONLY;
  finish_main(s);
}

static bool can_retry_lock_41(const byd_session_legacy_t *s)
{
  return !s->read_only && s->retry_41_enabled && !s->lock_retry_done && !s->lock_retry_active &&
         s->cmd == BYD_CMD_LOCK && s->step == BYD_STEP_PRIMARY &&
         s->pending_result == BYD_RESULT_REJECTED &&
         s->pending_code == BYD_LOCK_REJECT_CODE_41;
}

static void step_outcome(byd_session_legacy_t *s, const byd_link_ops_t *link, byd_result_t result,
                         byd_reason_t reason, uint8_t code, int64_t now_ms)
{
  if (s->lock_retry_active &&
      (result == BYD_RESULT_FAIL_BEFORE_TX || result == BYD_RESULT_CANCELLED)) {
    finish_lock_reject_41(s);
    return;
  }
  if (s->step == BYD_STEP_PRE) {
    after_pre_step(s, link, result, reason, code, now_ms);
    return;
  }
  if (s->step == BYD_STEP_POST) {
    if (s->step_cmd == BYD_CMD_AC_ON) s->ac_result = result;
    finish_main(s);
    return;
  }
  s->pending_result = result;
  s->pending_reason = reason;
  s->pending_code = code;
  if (result == BYD_RESULT_FAIL_BEFORE_TX && reason == BYD_REASON_LINK_UNAVAILABLE) {
    s->retryable = true;
  }
  complete_primary(s, link, now_ms);
}

static void finalize_verify(byd_session_legacy_t *s, const byd_link_ops_t *link,
                            byd_lock_verdict_t verdict, int64_t now_ms)
{
  s->lock_stable = byd_lock_report_stable(&s->lock.view, s->verify_after_ms, now_ms);
  s->lock_reason = verdict == BYD_VERDICT_MATCH ? BYD_REASON_STATUS_CONFIRMED
                   : verdict == BYD_VERDICT_OPPOSITE ? BYD_REASON_STATUS_MISMATCH
                                                     : BYD_REASON_ACK_ONLY;
  s->lock_finalized = true;
  if (s->pending_result == BYD_RESULT_OK) {
    s->verdict = verdict;
    s->pending_reason = s->lock_reason;
    s->pending_code = 0;
  } else {
    s->verdict = BYD_VERDICT_UNVERIFIED;
  }
  complete_primary(s, link, now_ms);
}

static void finalize_read(byd_session_legacy_t *s, int64_t now_ms)
{
  byd_lock_state_t state = byd_lock_public_state(s->lock.view.lock);
  bool stable = state != BYD_LOCK_UNKNOWN && byd_lock_report_stable(&s->lock.view, 0, now_ms);
  s->lock_stable = stable;
  s->lock_reason = stable ? BYD_REASON_STATUS_CONFIRMED : BYD_REASON_ACK_ONLY;
  s->lock_finalized = true;
  s->verdict = BYD_VERDICT_UNVERIFIED;
  finish(s, BYD_RESULT_OK, s->lock_reason, 0);
}

static void finalize_verify_limit(byd_session_legacy_t *s, const byd_link_ops_t *link,
                                  int64_t now_ms)
{
  byd_lock_verdict_t verdict = byd_lock_state_verdict(
      &s->lock, s->link_id, s->cmd == BYD_CMD_LOCK, s->verify_after_ms, now_ms);
  if (verdict != BYD_VERDICT_MATCH && verdict != BYD_VERDICT_OPPOSITE) {
    verdict = BYD_VERDICT_UNVERIFIED;
  }
  finalize_verify(s, link, verdict, now_ms);
}

static bool start_write(byd_session_legacy_t *s, const byd_link_ops_t *link, const uint8_t *frame,
                        size_t len, int64_t now_ms)
{
  int64_t deadline = byd_deadline_min(s->work_deadline_ms, now_ms + BYD_HOST_WRITE_MS);
  s->write_deadline_ms = deadline;
  if (now_ms >= deadline || len > sizeof(s->write_frame)) return false;
  memcpy(s->write_frame, frame, len);
  s->write_len = (uint8_t)len;
  s->ev_write_done = false;
  s->ev_write_may_have_sent = false;
  s->ev_write_at_ms = 0;
  s->write_pending = true;
  s->write_started_at_ms = now_ms;
  s->state = BYD_LEGACY_ST_WAIT_WRITE;
  if (link->request_write) link->request_write(link->ctx, s->tx_handle, s->write_frame, len, deadline);
  return true;
}

bool byd_session_legacy_step(byd_session_legacy_t *s, const byd_session_env_t *env, int64_t now_ms)
{
  if (!s || !env || !env->link) return true;
  const byd_link_ops_t *link = env->link;
  s->gatt_cache = env->gatt_cache;

  switch (s->state) {
    case BYD_LEGACY_ST_CONNECT: {
      if (!s->req_sent) {
        if (now_ms >= s->work_deadline_ms) {
          s->retryable = true;
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_TIMEOUT, 0);
          break;
        }
        s->ev_link_up = false;
        clear_link_failure(s);
        s->connect_started = true;
        s->wait_deadline_ms = byd_deadline_min(s->work_deadline_ms, now_ms + BYD_CONNECT_MS);
        s->req_sent = true;
        if (link->request_connect) {
          link->request_connect(link->ctx, s->key.mac, s->key.addr_type, s->wait_deadline_ms);
        }
        break;
      }
      if (s->ev_link_up) {
        s->ev_link_up = false;
        if (s->ev_link_up_status == BYD_LINK_OK) {
          s->conn = s->ev_link_up_conn;
          s->link_established = true;
          byd_gatt_handles_t handles;
          if (byd_gatt_cache_lookup(s->gatt_cache, &s->cache_key, &handles)) {
            s->cached = true;
            s->tx_handle = handles.tx_handle;
            s->rx_handle = handles.rx_handle;
            s->cccd_handle = handles.cccd_handle;
            s->state = BYD_LEGACY_ST_SUBSCRIBE;
          } else {
            s->cached = false;
            s->state = BYD_LEGACY_ST_DISCOVER;
          }
          s->req_sent = false;
        } else {
          s->retryable = true;
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_FAILED, 0);
        }
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        s->retryable = true;
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_FAILED, 0);
        break;
      }
      if (now_ms >= s->wait_deadline_ms) {
        s->retryable = true;
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_TIMEOUT, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_DISCOVER: {
      if (!s->req_sent) {
        if (now_ms >= s->work_deadline_ms) {
          s->retryable = true;
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_DISCOVER_FAILED, 0);
          break;
        }
        s->ev_discovered = false;
        clear_link_failure(s);
        s->wait_deadline_ms = byd_deadline_min(s->work_deadline_ms, now_ms + BYD_DISCOVER_MS);
        s->req_sent = true;
        byd_gatt_profile_t profile = legacy_profile();
        if (link->request_discover) link->request_discover(link->ctx, &profile, s->wait_deadline_ms);
        break;
      }
      if (s->ev_discovered) {
        s->ev_discovered = false;
        if (s->ev_discovered_status == BYD_LINK_OK && s->ev_tx_handle && s->ev_rx_handle &&
            s->ev_cccd_handle) {
          s->tx_handle = s->ev_tx_handle;
          s->rx_handle = s->ev_rx_handle;
          s->cccd_handle = s->ev_cccd_handle;
          s->state = BYD_LEGACY_ST_SUBSCRIBE;
          s->req_sent = false;
        } else {
          s->retryable = true;
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_DISCOVER_FAILED, 0);
        }
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        s->retryable = true;
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_DISCOVER_FAILED, 0);
        break;
      }
      if (now_ms >= s->wait_deadline_ms) {
        s->retryable = true;
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_DISCOVER_FAILED, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_SUBSCRIBE: {
      if (!s->req_sent) {
        if (now_ms >= s->work_deadline_ms) {
          subscribe_failed(s);
          break;
        }
        s->ev_subscribed = false;
        clear_link_failure(s);
        s->wait_deadline_ms = byd_deadline_min(s->work_deadline_ms, now_ms + BYD_REPLY_MS);
        s->req_sent = true;
        if (link->request_subscribe) {
          link->request_subscribe(link->ctx, s->cccd_handle, s->wait_deadline_ms);
        }
        break;
      }
      if (s->ev_subscribed) {
        s->ev_subscribed = false;
        if (s->ev_subscribed_status == BYD_LINK_OK) {
          // Drop anything left over from the idle period before authenticating.
          byd_session_drain_notifications(link);
          byd_reply_ring_clear(&s->replies);
          clear_link_failure(s);
          s->wake_left = BYD_LEGACY_WAKE_COUNT;
          s->state = BYD_LEGACY_ST_AUTH_WAKE_SEND;
        } else {
          subscribe_failed(s);
        }
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        subscribe_failed(s);
        break;
      }
      if (now_ms >= s->wait_deadline_ms) {
        subscribe_failed(s);
      }
      break;
    }

    case BYD_LEGACY_ST_AUTH_WAKE_SEND: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      if (now_ms >= s->work_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
        break;
      }
      if (s->wake_left == 0) {
        s->state = BYD_LEGACY_ST_AUTH_VERSION_SEND;
        break;
      }
      s->delay_ms = BYD_LEGACY_WAKE_GAP_MS;
      s->delay_next_state = s->wake_left > 1 ? BYD_LEGACY_ST_AUTH_WAKE_SEND
                                             : BYD_LEGACY_ST_AUTH_VERSION_SEND;
      s->delay_fail_reason = BYD_REASON_AUTH_TIMEOUT;
      s->delay_armed = false;
      s->wake_left--;
      s->write_is_control = false;
      s->write_next_state = BYD_LEGACY_ST_DELAY;
      s->write_fail_reason = BYD_REASON_AUTH_WRITE_FAILED;
      if (!start_write(s, link, byd_legacy_wake, sizeof(byd_legacy_wake), now_ms)) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_AUTH_VERSION_SEND: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      if (now_ms >= s->work_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
        break;
      }
      s->write_is_control = false;
      s->write_next_state = BYD_LEGACY_ST_AUTH_WAIT_VERSION;
      s->write_fail_reason = BYD_REASON_AUTH_WRITE_FAILED;
      s->wait_timeout_ms = BYD_REPLY_MS;
      s->reply_earliest_use_sent = false;
      s->reply_earliest_ms = now_ms;
      if (!start_write(s, link, byd_legacy_version, sizeof(byd_legacy_version), now_ms)) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_AUTH_WAIT_VERSION: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      byd_reply_t reply;
      if (byd_reply_ring_take(&s->replies, BYD_LEGACY_RSP_VERSION, s->reply_earliest_ms,
                              s->wait_deadline_ms, &reply)) {
        if (byd_legacy_parse_version(reply.data)) {
          s->delay_ms = BYD_LEGACY_STEP_GAP_MS;
          s->delay_next_state = BYD_LEGACY_ST_AUTH_KA_SEND;
          s->delay_fail_reason = BYD_REASON_AUTH_TIMEOUT;
          s->delay_armed = false;
          s->state = BYD_LEGACY_ST_DELAY;
        } else {
          if (s->cached) {
            invalidate_cache(s);
            s->retryable = true;
          }
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_VERSION_INVALID, 0);
        }
        break;
      }
      if (now_ms >= s->wait_deadline_ms) {
        if (s->cached) {
          invalidate_cache(s);
          s->retryable = true;
        }
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_AUTH_KA_SEND: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      if (now_ms >= s->work_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
        break;
      }
      s->write_is_control = false;
      s->write_next_state = BYD_LEGACY_ST_AUTH_WAIT_KA;
      s->write_fail_reason = BYD_REASON_AUTH_WRITE_FAILED;
      s->wait_timeout_ms = BYD_REPLY_MS;
      s->reply_earliest_use_sent = false;
      s->reply_earliest_ms = now_ms;
      if (!start_write(s, link, byd_legacy_ka, sizeof(byd_legacy_ka), now_ms)) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_AUTH_WAIT_KA: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      byd_reply_t reply;
      if (byd_reply_ring_take(&s->replies, BYD_LEGACY_RSP_KA, s->reply_earliest_ms,
                              s->wait_deadline_ms, &reply)) {
        uint16_t g2 = 0;
        if (byd_legacy_parse_ka(reply.data, &g2)) {
          s->g2 = g2;
          s->delay_ms = BYD_LEGACY_STEP_GAP_MS;
          s->delay_next_state = BYD_LEGACY_ST_AUTH_SEED;
          s->delay_fail_reason = BYD_REASON_AUTH_TIMEOUT;
          s->delay_armed = false;
          s->state = BYD_LEGACY_ST_DELAY;
        } else {
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_KA_INVALID, 0);
        }
        break;
      }
      if (now_ms >= s->wait_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_AUTH_SEED: {
      byd_legacy_derive_seed(s->g2, s->seed);
      s->state = BYD_LEGACY_ST_AUTH_UID_SEND;
      break;
    }

    case BYD_LEGACY_ST_AUTH_UID_SEND: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      if (now_ms >= s->work_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
        break;
      }
      s->auth_started_ms = now_ms;
      s->reply_earliest_ms = now_ms;
      s->reply_earliest_use_sent = false;
      uint8_t frame[BYD_FRAME_LEN];
      byd_legacy_build_uid_frame(s->key.uid, s->seed, frame);
      s->delay_ms = BYD_LEGACY_STEP_GAP_MS;
      s->delay_next_state = BYD_LEGACY_ST_AUTH_PWD_SEND;
      s->delay_fail_reason = BYD_REASON_AUTH_TIMEOUT;
      s->delay_armed = false;
      s->write_is_control = false;
      s->write_next_state = BYD_LEGACY_ST_DELAY;
      s->write_fail_reason = BYD_REASON_AUTH_WRITE_FAILED;
      bool started = start_write(s, link, frame, sizeof(frame), now_ms);
      byd_zeroize(frame, sizeof(frame));
      if (!started) finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED, 0);
      break;
    }

    case BYD_LEGACY_ST_AUTH_PWD_SEND: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      if (now_ms >= s->work_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
        break;
      }
      s->pwd_sent_ms = now_ms;
      uint8_t frame[BYD_FRAME_LEN];
      byd_legacy_build_pwd_frame(s->pwd14, s->seed, frame);
      s->write_is_control = false;
      s->write_next_state = BYD_LEGACY_ST_AUTH_WAIT_AUTH;
      s->write_fail_reason = BYD_REASON_AUTH_WRITE_FAILED;
      s->wait_timeout_ms = BYD_REPLY_MS;
      s->reply_earliest_use_sent = false;
      bool started = start_write(s, link, frame, sizeof(frame), now_ms);
      byd_zeroize(frame, sizeof(frame));
      if (!started) finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED, 0);
      break;
    }

    case BYD_LEGACY_ST_AUTH_WAIT_AUTH: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      for (;;) {
        byd_reply_t reply;
        if (!byd_reply_ring_take(&s->replies, BYD_LEGACY_RSP_AUTH, s->reply_earliest_ms,
                                 s->wait_deadline_ms, &reply)) break;
        uint8_t kind = 0, status = 0;
        if (!byd_legacy_parse_auth_reply(reply.data, &kind, &status)) continue;
        if (kind == BYD_LEGACY_AUTH_PWD && reply.at_ms < s->pwd_sent_ms) continue;
        if (status == 0) {
          finish(s, BYD_RESULT_AUTH_REJECTED, BYD_REASON_AUTH_REJECTED, 0);
          goto auth_reply_done;
        }
        if (byd_legacy_parse_auth(reply.data)) {
          if (!s->cached && !s->cache_saved) {
            byd_gatt_handles_t handles;
            handles.tx_handle = s->tx_handle;
            handles.rx_handle = s->rx_handle;
            handles.cccd_handle = s->cccd_handle;
            byd_gatt_cache_save(s->gatt_cache, &s->cache_key, &handles);
            s->cache_saved = true;
          }
          if (!s->read_only) {
            start_step(s, s->plan_pre ? BYD_STEP_PRE : BYD_STEP_PRIMARY);
          }
          byd_legacy_state_t next =
              s->read_only ? BYD_LEGACY_ST_VERIFY_GATE : BYD_LEGACY_ST_CONTROL_SEND;
          int64_t guard = BYD_LEGACY_GUARD_MS - (now_ms - s->pwd_sent_ms);
          if (guard > 0) {
            s->delay_ms = guard;
            s->delay_next_state = next;
            s->delay_fail_reason = BYD_REASON_AUTH_TIMEOUT;
            s->delay_armed = false;
            s->state = BYD_LEGACY_ST_DELAY;
          } else {
            s->state = next;
          }
          goto auth_reply_done;
        }
      }
    auth_reply_done:
      if (s->state == BYD_LEGACY_ST_AUTH_WAIT_AUTH && now_ms >= s->wait_deadline_ms) {
        finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT, 0);
      }
      break;
    }

    case BYD_LEGACY_ST_CONTROL_SEND: {
      if (s->cancel_after_tx) {
        if (s->lock_retry_active) {
          finish_lock_reject_41(s);
        } else if (s->step == BYD_STEP_POST) {
          finish_main(s);
        } else {
          finish(s, BYD_RESULT_CANCELLED, BYD_REASON_CANCELLED, 0);
        }
        break;
      }
      if (s->step == BYD_STEP_PRIMARY && !s->lock_retry_active) init_lock_observation(s, now_ms);
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        if (s->lock_retry_active) {
          finish_lock_reject_41(s);
          break;
        }
        if (s->cached) invalidate_cache(s);
        step_outcome(s, link, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE, 0, now_ms);
        break;
      }
      if (now_ms >= s->work_deadline_ms) {
        if (s->lock_retry_active) {
          finish_lock_reject_41(s);
          break;
        }
        step_outcome(s, link, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE, 0, now_ms);
        break;
      }
      if (env->tx_gate && !env->tx_gate(s->step_cmd, env->tx_gate_ctx)) {
        if (s->lock_retry_active) {
          finish_lock_reject_41(s);
        } else if (s->step == BYD_STEP_PRIMARY) {
          finish(s, BYD_RESULT_CANCELLED, BYD_REASON_HOOK_DENIED, 0);
        } else {
          step_outcome(s, link, BYD_RESULT_CANCELLED, BYD_REASON_HOOK_DENIED, 0, now_ms);
        }
        break;
      }
      if (link->link_up && !link->link_up(link->ctx)) {
        if (s->lock_retry_active) {
          finish_lock_reject_41(s);
          break;
        }
        step_outcome(s, link, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE, 0, now_ms);
        break;
      }
      // Discard unsolicited or late replies from the idle period.
      byd_session_drain_notifications(link);
      byd_reply_ring_clear(&s->replies);
      s->ev_write_done = false;
      uint8_t frame[BYD_FRAME_LEN];
      byd_legacy_build_ctrl_frame(s->step_cmd, s->counter, s->key.uid, s->pwd14, s->seed,
                                  frame);
      s->counter++;
      s->write_is_control = true;
      s->write_next_state = BYD_LEGACY_ST_WAIT_ACK;
      s->write_fail_reason = BYD_REASON_WRITE_FAILED;
      s->wait_timeout_ms = BYD_REPLY_MS;
      s->reply_earliest_use_sent = true;
      bool started = start_write(s, link, frame, sizeof(frame), now_ms);
      byd_zeroize(frame, sizeof(frame));
      if (!started) {
        step_outcome(s, link, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_WRITE_FAILED, 0, now_ms);
        break;
      }
      s->control_write_issued = true;
      s->control_steps_started++;
      if (s->step_cmd == BYD_CMD_AC_ON && s->step == BYD_STEP_POST) {
        s->ac_attempted = true;
        s->ac_result = BYD_RESULT_FAIL_BEFORE_TX;
      }
      break;
    }

    case BYD_LEGACY_ST_WAIT_WRITE: {
      // The lock subscription write is best-effort: verification keeps
      // listening regardless of the write outcome.
      if (s->write_next_state == BYD_LEGACY_ST_VERIFY_LISTEN) {
        if (s->ev_write_done || now_ms >= s->write_deadline_ms || s->ev_link_down ||
            s->ev_adapter_error) {
          s->ev_write_done = false;
          s->write_pending = false;
          s->state = BYD_LEGACY_ST_VERIFY_LISTEN;
        }
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        s->write_pending = false;
        if (s->write_is_control) {
          if (s->cached) invalidate_cache(s);
          step_outcome(s, link, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE, 0, now_ms);
        } else {
          finish_link_unavailable(s);
        }
        break;
      }
      if (s->ev_write_done) {
        s->ev_write_done = false;
        s->write_pending = false;
        if (s->ev_write_status == BYD_LINK_OK) {
          int64_t at = s->ev_write_at_ms > 0 ? s->ev_write_at_ms : now_ms;
          if (at > now_ms) at = now_ms;
          if (at < s->write_started_at_ms) at = s->write_started_at_ms;
          s->sent_at_ms = at;
          if (s->reply_earliest_use_sent) s->reply_earliest_ms = at;
          s->wait_deadline_ms = byd_deadline_min(s->work_deadline_ms, at + s->wait_timeout_ms);
          s->state = s->write_next_state;
        } else if (s->write_is_control) {
          byd_result_t result;
          byd_reason_t reason;
          if (s->ev_write_may_have_sent) {
            result = BYD_RESULT_TX_NO_ACK;
            reason = BYD_REASON_NO_ACK;
          } else if (s->ev_write_status == BYD_LINK_ERR_NOT_CONNECTED) {
            result = BYD_RESULT_FAIL_BEFORE_TX;
            reason = BYD_REASON_LINK_UNAVAILABLE;
          } else {
            result = BYD_RESULT_FAIL_BEFORE_TX;
            reason = BYD_REASON_WRITE_FAILED;
          }
          if (s->cached && (s->ev_write_status == BYD_LINK_ERR_NOT_CONNECTED ||
                            s->ev_write_status == BYD_LINK_ERR_TIMEOUT || s->ev_write_may_have_sent)) {
            invalidate_cache(s);
          }
          step_outcome(s, link, result, reason, 0, now_ms);
        } else {
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, s->write_fail_reason, 0);
        }
        break;
      }
      if (now_ms >= s->write_deadline_ms) {
        s->write_pending = false;
        if (s->write_is_control) {
          if (s->cached) invalidate_cache(s);
          step_outcome(s, link, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK, 0, now_ms);
        } else {
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, s->write_fail_reason, 0);
        }
      }
      break;
    }

    case BYD_LEGACY_ST_WAIT_ACK: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        if (s->cached) invalidate_cache(s);
        step_outcome(s, link, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK, 0, now_ms);
        break;
      }
      for (;;) {
        byd_reply_t reply;
        if (!byd_reply_ring_take(&s->replies, BYD_LEGACY_RSP_CONTROL, s->reply_earliest_ms,
                                 s->wait_deadline_ms, &reply)) break;
        uint8_t status = 0;
        if (!byd_legacy_parse_control(reply.data, s->step_cmd, &status)) continue;
        byd_result_t result = status == 1 ? BYD_RESULT_OK : BYD_RESULT_REJECTED;
        byd_reason_t reason = status == 1 ? BYD_REASON_ACK_ONLY : BYD_REASON_ACK_REJECTED;
        uint8_t code = status == 1 ? 0 : status;
        if (s->step == BYD_STEP_PRIMARY &&
            (byd_command_is_unlock(s->cmd) || s->cmd == BYD_CMD_LOCK)) {
          begin_verify(s, now_ms, reply.at_ms, result, reason, code);
          break;
        }
        int64_t guard = BYD_LEGACY_GUARD_MS - (now_ms - s->sent_at_ms);
        if (guard > 0 && now_ms + guard < s->work_deadline_ms) {
          s->guard_result = result;
          s->guard_reason = reason;
          s->guard_code = code;
          s->guard_until_ms = now_ms + guard;
          s->state = BYD_LEGACY_ST_ACK_GUARD;
        } else {
          step_outcome(s, link, result, reason, code, now_ms);
        }
        break;
      }
      if (s->state == BYD_LEGACY_ST_WAIT_ACK && now_ms >= s->wait_deadline_ms) {
        step_outcome(s, link, BYD_RESULT_TX_NO_ACK, BYD_REASON_ACK_TIMEOUT, 0, now_ms);
      }
      break;
    }

    case BYD_LEGACY_ST_ACK_GUARD: {
      if (s->ev_link_down || s->ev_adapter_error || now_ms >= s->guard_until_ms) {
        clear_link_failure(s);
        step_outcome(s, link, s->guard_result, s->guard_reason, s->guard_code, now_ms);
      }
      break;
    }

    case BYD_LEGACY_ST_VERIFY_DELAY: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        if (s->cached) invalidate_cache(s);
        finalize_verify(s, link, BYD_VERDICT_UNVERIFIED, now_ms);
        break;
      }
      if (now_ms >= s->verify_delay_until_ms) s->state = BYD_LEGACY_ST_VERIFY_GATE;
      break;
    }

    case BYD_LEGACY_ST_VERIFY_GATE: {
      if (!s->auth_ready) {
        init_lock_observation(s, now_ms);
        s->verify_after_ms = 0;
        s->verify_limit_ms = s->work_deadline_ms;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        if (s->cached) invalidate_cache(s);
        if (s->read_only) {
          finalize_read(s, now_ms);
        } else {
          finalize_verify(s, link, BYD_VERDICT_UNVERIFIED, now_ms);
        }
        break;
      }
      if (now_ms >= s->verify_limit_ms) {
        if (s->read_only) {
          finalize_read(s, now_ms);
        } else {
          finalize_verify_limit(s, link, now_ms);
        }
        break;
      }
      // Give the vehicle time to leave handshake mode before subscribing.
      if (now_ms < s->auth_at_ms + BYD_LOCK_SUBSCRIBE_AFTER_AUTH_MS) break;
      if (now_ms + BYD_HOST_WRITE_MS >= s->verify_limit_ms) {
        s->state = BYD_LEGACY_ST_VERIFY_LISTEN;
        break;
      }
      uint8_t sub[BYD_FRAME_LEN];
      bool made = byd_legacy_subscribe_lock(s->seed, sub);
      bool started = false;
      if (made) {
        s->write_is_control = false;
        s->write_next_state = BYD_LEGACY_ST_VERIFY_LISTEN;
        s->write_fail_reason = BYD_REASON_UNKNOWN;
        started = start_write(s, link, sub, sizeof(sub), now_ms);
      }
      byd_zeroize(sub, sizeof(sub));
      byd_lock_state_submitted(&s->lock, s->link_id, started);
      if (!started) s->state = BYD_LEGACY_ST_VERIFY_LISTEN;
      break;
    }

    case BYD_LEGACY_ST_VERIFY_LISTEN: {
      if (s->read_only) {
        byd_lock_state_t st = byd_lock_public_state(s->lock.view.lock);
        if (s->ev_link_down || s->ev_adapter_error) {
          clear_link_failure(s);
          finalize_read(s, now_ms);
          break;
        }
        if (st != BYD_LOCK_UNKNOWN && byd_lock_report_stable(&s->lock.view, 0, now_ms)) {
          finalize_read(s, now_ms);
          break;
        }
        if (now_ms >= s->verify_limit_ms) finalize_read(s, now_ms);
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        if (s->cached) invalidate_cache(s);
        finalize_verify(s, link, BYD_VERDICT_UNVERIFIED, now_ms);
        break;
      }
      byd_lock_verdict_t verdict = byd_lock_state_verdict(
          &s->lock, s->link_id, s->cmd == BYD_CMD_LOCK, s->verify_after_ms, now_ms);
      if (verdict == BYD_VERDICT_MATCH) {
        finalize_verify(s, link, BYD_VERDICT_MATCH, now_ms);
        break;
      }
      if (can_retry_lock_41(s) && verdict == BYD_VERDICT_OPPOSITE &&
          s->lock.view.last_not_unlocked_at <= s->verify_after_ms) {
        const int64_t wait = s->lock_step_ms < BYD_LOCK_RETRY_41_MIN_MS
                                 ? BYD_LOCK_RETRY_41_MIN_MS
                                 : s->lock_step_ms;
        const int64_t retry_at = now_ms + wait;
        if (retry_at + BYD_HOST_WRITE_MS < s->work_deadline_ms) {
          s->lock_retry_done = true;
          s->lock_reject_at_ms = s->verify_after_ms;
          s->lock_retry_at_ms = retry_at;
          s->state = BYD_LEGACY_ST_RETRY_41_WAIT;
          break;
        }
      }
      if (now_ms >= s->verify_limit_ms) {
        finalize_verify(s, link,
                        verdict == BYD_VERDICT_OPPOSITE ? BYD_VERDICT_OPPOSITE
                                                        : BYD_VERDICT_UNVERIFIED,
                        now_ms);
      }
      break;
    }

    case BYD_LEGACY_ST_SEQUENCE_WAIT: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        if (s->seq_next_step == BYD_STEP_POST) {
          finish_main(s);
        } else {
          finish_link_unavailable(s);
        }
        break;
      }
      if (s->cancel_after_tx) {
        if (s->seq_next_step == BYD_STEP_POST) {
          finish_main(s);
        } else {
          finish(s, BYD_RESULT_CANCELLED, BYD_REASON_CANCELLED, 0);
        }
        break;
      }
      if (now_ms >= s->seq_wait_until_ms) s->state = BYD_LEGACY_ST_CONTROL_SEND;
      break;
    }

    case BYD_LEGACY_ST_DELAY: {
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        finish_link_unavailable(s);
        break;
      }
      if (!s->delay_armed) {
        if (now_ms + s->delay_ms >= s->work_deadline_ms) {
          finish(s, BYD_RESULT_FAIL_BEFORE_TX, s->delay_fail_reason, 0);
          break;
        }
        s->delay_until_ms = now_ms + s->delay_ms;
        s->delay_armed = true;
        break;
      }
      if (now_ms >= s->delay_until_ms) {
        s->delay_armed = false;
        s->state = s->delay_next_state;
      }
      break;
    }

    case BYD_LEGACY_ST_RETRY_41_WAIT: {
      if (s->cancel_after_tx) {
        finish(s, BYD_RESULT_CANCELLED, BYD_REASON_CANCELLED, 0);
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error ||
          s->lock.view.last_not_unlocked_at > s->lock_reject_at_ms ||
          now_ms >= s->work_deadline_ms) {
        clear_link_failure(s);
        finish_lock_reject_41(s);
        break;
      }
      if (now_ms < s->lock_retry_at_ms) break;
      const byd_lock_verdict_t still = byd_lock_state_verdict(
          &s->lock, s->link_id, false, s->lock_reject_at_ms, now_ms);
      if (still != BYD_VERDICT_MATCH ||
          s->lock.view.last_not_unlocked_at > s->lock_reject_at_ms ||
          now_ms + BYD_HOST_WRITE_MS >= s->work_deadline_ms ||
          (link->link_up && !link->link_up(link->ctx))) {
        finish_lock_reject_41(s);
        break;
      }
      s->lock_retry_at_ms = 0;
      s->lock_retry_active = true;
      s->step = BYD_STEP_PRIMARY;
      s->step_cmd = BYD_CMD_LOCK;
      s->state = BYD_LEGACY_ST_CONTROL_SEND;
      break;
    }

    case BYD_LEGACY_ST_AC_GATE: {
      if (s->cancel_after_tx || s->ev_link_down || s->ev_adapter_error ||
          (link->link_up && !link->link_up(link->ctx))) {
        clear_link_failure(s);
        s->ac_result = BYD_RESULT_CANCELLED;
        finish_main(s);
        break;
      }
      const byd_ac_gate_result_t gate = s->ac_gate != NULL
                                            ? s->ac_gate(s->ac_gate_ctx, s->ac_gate_deadline_ms)
                                            : BYD_AC_GATE_ALLOW;
      if (gate == BYD_AC_GATE_ALLOW) {
        s->state = BYD_LEGACY_ST_CONTROL_SEND;
        break;
      }
      if (gate == BYD_AC_GATE_DENY || now_ms >= s->ac_gate_deadline_ms ||
          now_ms + BYD_HOST_WRITE_MS >= s->work_deadline_ms) {
        s->ac_result = BYD_RESULT_CANCELLED;
        finish_main(s);
      }
      break;
    }

    case BYD_LEGACY_ST_CLOSE: {
      if (!s->close_started) {
        s->close_deadline_ms = byd_deadline_min(s->task_deadline_ms, now_ms + BYD_CLOSE_MAX_MS);
        s->ev_link_down = false;
        s->ev_adapter_error = false;
        s->close_started = true;
        if (link->request_disconnect) link->request_disconnect(link->ctx, s->close_deadline_ms);
        break;
      }
      if (s->ev_link_down || s->ev_adapter_error) {
        clear_link_failure(s);
        s->state = BYD_LEGACY_ST_DONE;
        s->done = true;
        break;
      }
      if (now_ms >= s->close_deadline_ms) {
        s->state = BYD_LEGACY_ST_DONE;
        s->done = true;
      }
      break;
    }

    case BYD_LEGACY_ST_DONE:
      s->done = true;
      return true;

    default:
      finish(s, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_UNKNOWN, 0);
      break;
  }

  return s->done;
}

byd_state_t byd_session_legacy_state(const byd_session_legacy_t *s)
{
  if (!s) return BYD_STATE_IDLE;
  switch (s->state) {
    case BYD_LEGACY_ST_CONNECT: return BYD_STATE_CONNECTING;
    case BYD_LEGACY_ST_DISCOVER: return BYD_STATE_DISCOVERING;
    case BYD_LEGACY_ST_SUBSCRIBE: return BYD_STATE_SUBSCRIBING;
    case BYD_LEGACY_ST_CONTROL_SEND: return BYD_STATE_SENDING;
    case BYD_LEGACY_ST_WAIT_WRITE:
      if (s->write_next_state == BYD_LEGACY_ST_VERIFY_LISTEN) return BYD_STATE_VERIFYING_LOCK;
      return s->write_is_control ? BYD_STATE_SENDING : BYD_STATE_AUTHENTICATING;
    case BYD_LEGACY_ST_WAIT_ACK:
    case BYD_LEGACY_ST_ACK_GUARD: return BYD_STATE_WAITING_ACK;
    case BYD_LEGACY_ST_VERIFY_DELAY:
    case BYD_LEGACY_ST_VERIFY_GATE:
    case BYD_LEGACY_ST_VERIFY_LISTEN:
    case BYD_LEGACY_ST_RETRY_41_WAIT: return BYD_STATE_VERIFYING_LOCK;
    case BYD_LEGACY_ST_AC_GATE: return BYD_STATE_SENDING;
    case BYD_LEGACY_ST_SEQUENCE_WAIT: return BYD_STATE_SEQUENCE_WAIT;
    case BYD_LEGACY_ST_CLOSE: return BYD_STATE_CLOSING;
    case BYD_LEGACY_ST_DONE: return BYD_STATE_IDLE;
    default: return BYD_STATE_AUTHENTICATING;
  }
}

bool byd_session_legacy_can_cancel(const byd_session_legacy_t *s)
{
  return s && !s->done && !s->control_write_issued && s->state != BYD_LEGACY_ST_CLOSE &&
         s->state != BYD_LEGACY_ST_DONE;
}

void byd_session_legacy_cancel(byd_session_legacy_t *s)
{
  if (!s || s->done || s->state == BYD_LEGACY_ST_CLOSE || s->state == BYD_LEGACY_ST_DONE) return;
  if (!byd_session_legacy_can_cancel(s)) {
    s->cancel_after_tx = true;
    return;
  }
  s->result = BYD_RESULT_CANCELLED;
  s->reason = BYD_REASON_CANCELLED;
  s->reject_code = 0;
  s->state = BYD_LEGACY_ST_CLOSE;
  s->close_started = false;
  s->req_sent = false;
  s->write_pending = false;
  s->delay_armed = false;
}

void byd_session_legacy_release(byd_session_legacy_t *s)
{
  if (s) byd_zeroize(s, sizeof(*s));
}

bool byd_session_legacy_lock_info(const byd_session_legacy_t *s, uint32_t elapsed_ms,
                                  byd_lock_info_t *out)
{
  if (!s || !out || !s->lock_info_valid) return false;
  byd_lock_state_t state = byd_lock_public_state(s->lock.view.lock);
  out->state = state;
  out->valid = s->lock_stable && state != BYD_LOCK_UNKNOWN;
  out->stable = s->lock_stable;
  out->reason = s->lock_reason;
  out->elapsed_ms = elapsed_ms;
  out->reports = s->lock.frames;
  out->ignored = s->lock.ignored;
  return true;
}
