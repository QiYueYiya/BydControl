#include "byd_controller.h"

#include <string.h>

#include "port/byd_port.h"
#include "protocol/byd_legacy_crypto.h"

// ---------------------------------------------------------------------------
// Validation helpers
// ---------------------------------------------------------------------------

static bool all_zero(const uint8_t *data, size_t len)
{
  for (size_t i = 0; i < len; ++i) {
    if (data[i] != 0) return false;
  }
  return true;
}

static bool all_ff(const uint8_t *data, size_t len)
{
  for (size_t i = 0; i < len; ++i) {
    if (data[i] != 0xff) return false;
  }
  return true;
}

static bool valid_mac(const uint8_t mac[BYD_MAC_LEN])
{
  return mac && !all_zero(mac, BYD_MAC_LEN) && !all_ff(mac, BYD_MAC_LEN);
}

static bool valid_legacy_key(const byd_legacy_key_t *key)
{
  if (!key || !valid_mac(key->mac) || key->addr_type > 1) return false;
  for (size_t i = 0; i < BYD_LEGACY_UID_LEN; ++i) {
    if (key->uid[i] < '0' || key->uid[i] > '9') return false;
  }
  if (all_zero(key->uid, BYD_LEGACY_UID_LEN)) return false;
  uint8_t pwd14[BYD_LEGACY_PWD_LEN];
  if (!byd_legacy_pwd_decode(key->pwd, pwd14)) return false;
  bool pwd_zero = all_zero(pwd14, BYD_LEGACY_PWD_LEN);
  byd_zeroize(pwd14, sizeof(pwd14));
  if (pwd_zero) return false;
  return true;
}

static bool valid_dk_key(const byd_dk_key_t *key)
{
  if (!key || !valid_mac(key->mac) || key->addr_type > 1) return false;
  if (key->dk_len == 0 || key->dk_len > BYD_DK_MAX_LEN) return false;
  if (all_zero(key->dk, key->dk_len)) return false;
  return true;
}

static byd_key_family_t select_family(const byd_controller_t *c)
{
  if (c->preferred == BYD_KEY_LEGACY) return c->legacy_configured ? BYD_KEY_LEGACY : BYD_KEY_NONE;
  if (c->preferred == BYD_KEY_DK) return c->dk_configured ? BYD_KEY_DK : BYD_KEY_NONE;
  if (c->dk_configured) return BYD_KEY_DK;
  if (c->legacy_configured) return BYD_KEY_LEGACY;
  return BYD_KEY_NONE;
}

// ---------------------------------------------------------------------------
// Lifecycle and configuration
// ---------------------------------------------------------------------------

void byd_controller_init(byd_controller_t *c, const byd_link_ops_t *link,
                         const byd_callbacks_t *callbacks)
{
  memset(c, 0, sizeof(*c));
  if (link) c->link = *link;
  if (callbacks) c->callbacks = *callbacks;
  c->state = BYD_STATE_IDLE;
  c->last_stage = BYD_STAGE_IDLE;
}

bool byd_controller_begin(byd_controller_t *c)
{
  if (!c || !c->link.begin) return false;
  c->begun = c->link.begin(c->link.ctx);
  return c->begun;
}

void byd_controller_end(byd_controller_t *c)
{
  if (!c) return;
  if (c->active) {
    if (c->current_family == BYD_KEY_LEGACY) byd_session_legacy_release(&c->legacy);
    else byd_session_dk_release(&c->dk);
    c->active = false;
  }
  byd_session_legacy_release(&c->legacy);
  byd_session_dk_release(&c->dk);
  c->q_head = 0;
  c->q_count = 0;
  c->cancel_requested = false;
  c->retry_backoff = false;
  c->retry_count = 0;
  c->retry_until_ms = 0;
  c->state = BYD_STATE_IDLE;
  if (c->begun && c->link.end) c->link.end(c->link.ctx);
  c->begun = false;
  byd_zeroize(&c->legacy_key, sizeof(c->legacy_key));
  byd_zeroize(&c->dk_key, sizeof(c->dk_key));
  c->legacy_configured = false;
  c->dk_configured = false;
  c->has_result = false;
  c->has_lock = false;
}

bool byd_controller_set_legacy_key(byd_controller_t *c, const byd_legacy_key_t *key)
{
  if (!c || !valid_legacy_key(key)) return false;
  c->legacy_key = *key;
  c->legacy_configured = true;
  return true;
}

bool byd_controller_set_dk_key(byd_controller_t *c, const byd_dk_key_t *key)
{
  if (!c || !valid_dk_key(key)) return false;
  memset(&c->dk_key, 0, sizeof(c->dk_key));
  memcpy(c->dk_key.mac, key->mac, sizeof(c->dk_key.mac));
  c->dk_key.addr_type = key->addr_type;
  c->dk_key.key_slot = key->key_slot;
  c->dk_key.dk_len = key->dk_len;
  memcpy(c->dk_key.dk, key->dk, key->dk_len);
  c->dk_configured = true;
  return true;
}

void byd_controller_clear_keys(byd_controller_t *c)
{
  if (!c) return;
  byd_zeroize(&c->legacy_key, sizeof(c->legacy_key));
  byd_zeroize(&c->dk_key, sizeof(c->dk_key));
  c->legacy_configured = false;
  c->dk_configured = false;
}

void byd_controller_set_preferred_family(byd_controller_t *c, byd_key_family_t family)
{
  if (!c) return;
  if (family == BYD_KEY_NONE || family == BYD_KEY_LEGACY || family == BYD_KEY_DK) {
    c->preferred = family;
  }
}

void byd_controller_set_callbacks(byd_controller_t *c, const byd_callbacks_t *callbacks)
{
  if (!c) return;
  if (callbacks) {
    c->callbacks = *callbacks;
  } else {
    memset(&c->callbacks, 0, sizeof(c->callbacks));
  }
}

void byd_controller_set_tx_gate(byd_controller_t *c, byd_tx_gate_fn gate, void *ctx)
{
  if (!c) return;
  c->tx_gate = gate;
  c->tx_gate_ctx = ctx;
}

void byd_controller_set_gatt_cache(byd_controller_t *c, const byd_gatt_cache_ops_t *cache)
{
  if (!c) return;
  if (!cache) {
    memset(&c->gatt_cache, 0, sizeof(c->gatt_cache));
    c->gatt_cache_set = false;
    return;
  }
  c->gatt_cache = *cache;
  c->gatt_cache_set = true;
}

// ---------------------------------------------------------------------------
// Queue submission
// ---------------------------------------------------------------------------

static uint32_t clamp_read_timeout(uint32_t timeout_ms)
{
  if (timeout_ms == 0) timeout_ms = BYD_LOCK_READ_DEFAULT_MS;
  if (timeout_ms < BYD_LOCK_READ_MIN_MS) timeout_ms = BYD_LOCK_READ_MIN_MS;
  if (timeout_ms > BYD_LOCK_READ_MAX_MS) timeout_ms = BYD_LOCK_READ_MAX_MS;
  return timeout_ms;
}

byd_accept_t byd_controller_submit(byd_controller_t *c, const byd_request_t *request)
{
  if (!c || !request) return BYD_ACCEPT_INVALID_ARG;
  byd_request_t req = *request;
  if (req.kind == BYD_TASK_LOCK_READ) {
    if (req.cmd != 0) return BYD_ACCEPT_INVALID_ARG;
    req.timeout_ms = clamp_read_timeout(req.timeout_ms);
  } else if (req.kind == BYD_TASK_COMMAND) {
    if (!byd_command_is_valid(req.cmd)) return BYD_ACCEPT_INVALID_ARG;
    if (req.cmd == BYD_CMD_LOCK) {
      if (req.lock.power_cmd != 0 && !byd_command_is_power(req.lock.power_cmd)) {
        return BYD_ACCEPT_INVALID_ARG;
      }
      if (req.lock.window_cmd != 0 && !byd_command_is_window(req.lock.window_cmd)) {
        return BYD_ACCEPT_INVALID_ARG;
      }
      if (req.lock.lock_step_ms > BYD_LOCK_STEP_MAX_MS) {
        return BYD_ACCEPT_INVALID_ARG;
      }
    }
  } else {
    return BYD_ACCEPT_INVALID_ARG;
  }
  if (select_family(c) == BYD_KEY_NONE) return BYD_ACCEPT_NOT_CONFIGURED;
  if (c->q_count >= BYD_QUEUE_DEPTH) return BYD_ACCEPT_QUEUE_FULL;
  c->queue[(c->q_head + c->q_count) % BYD_QUEUE_DEPTH] = req;
  c->q_count++;
  return BYD_ACCEPT_ACCEPTED;
}

byd_accept_t byd_controller_unlock(byd_controller_t *c, const byd_unlock_options_t *opt)
{
  byd_request_t req;
  memset(&req, 0, sizeof(req));
  req.kind = BYD_TASK_COMMAND;
  req.cmd = BYD_CMD_UNLOCK;
  if (opt) req.unlock = *opt;
  return byd_controller_submit(c, &req);
}

byd_accept_t byd_controller_lock(byd_controller_t *c, const byd_lock_options_t *opt)
{
  byd_request_t req;
  memset(&req, 0, sizeof(req));
  req.kind = BYD_TASK_COMMAND;
  req.cmd = BYD_CMD_LOCK;
  if (opt) req.lock = *opt;
  return byd_controller_submit(c, &req);
}

static byd_accept_t submit_simple(byd_controller_t *c, uint8_t cmd)
{
  byd_request_t req;
  memset(&req, 0, sizeof(req));
  req.kind = BYD_TASK_COMMAND;
  req.cmd = cmd;
  return byd_controller_submit(c, &req);
}

byd_accept_t byd_controller_ac_on(byd_controller_t *c)
{
  return submit_simple(c, BYD_CMD_AC_ON);
}

byd_accept_t byd_controller_open_trunk(byd_controller_t *c)
{
  return submit_simple(c, BYD_CMD_OPEN_TRUNK);
}

byd_accept_t byd_controller_power_off(byd_controller_t *c)
{
  return submit_simple(c, BYD_CMD_POWER_OFF);
}

byd_accept_t byd_controller_close_windows(byd_controller_t *c)
{
  return submit_simple(c, BYD_CMD_CLOSE_WINDOWS);
}

byd_accept_t byd_controller_request_lock_state(byd_controller_t *c, uint32_t timeout_ms)
{
  if (!c) return BYD_ACCEPT_INVALID_ARG;
  byd_request_t req;
  memset(&req, 0, sizeof(req));
  req.kind = BYD_TASK_LOCK_READ;
  req.cmd = 0;
  req.timeout_ms = clamp_read_timeout(timeout_ms);
  return byd_controller_submit(c, &req);
}

// ---------------------------------------------------------------------------
// Polling, progress, result delivery
// ---------------------------------------------------------------------------

static byd_stage_t stage_for_state(byd_state_t state)
{
  switch (state) {
    case BYD_STATE_CONNECTING: return BYD_STAGE_CONNECT;
    case BYD_STATE_DISCOVERING: return BYD_STAGE_DISCOVER;
    case BYD_STATE_SUBSCRIBING: return BYD_STAGE_SUBSCRIBE;
    case BYD_STATE_AUTHENTICATING: return BYD_STAGE_AUTH;
    case BYD_STATE_SENDING: return BYD_STAGE_SEND;
    case BYD_STATE_WAITING_ACK: return BYD_STAGE_WAIT_ACK;
    case BYD_STATE_VERIFYING_LOCK: return BYD_STAGE_VERIFY;
    case BYD_STATE_SEQUENCE_WAIT: return BYD_STAGE_SEQUENCE_WAIT;
    case BYD_STATE_RETRY_BACKOFF: return BYD_STAGE_RETRY_BACKOFF;
    case BYD_STATE_CLOSING: return BYD_STAGE_CLOSE;
    default: return BYD_STAGE_IDLE;
  }
}

static void emit_progress(byd_controller_t *c, byd_stage_t stage, int64_t now_ms)
{
  if (c->last_stage == stage) return;
  c->last_stage = stage;
  if (!c->callbacks.on_progress) return;
  byd_progress_t progress;
  progress.stage = stage;
  progress.elapsed_ms = now_ms >= c->task_start_ms ? (uint32_t)(now_ms - c->task_start_ms) : 0;
  c->callbacks.on_progress(&progress, c->callbacks.ctx);
}

static void update_state(byd_controller_t *c, byd_state_t state, int64_t now_ms)
{
  c->state = state;
  emit_progress(c, stage_for_state(state), now_ms);
}

static void publish_result(byd_controller_t *c, const byd_result_info_t *info, int64_t now_ms)
{
  (void)now_ms;
  c->last_result = *info;
  c->has_result = true;
  if (c->callbacks.on_result) c->callbacks.on_result(&c->last_result, c->callbacks.ctx);
}

static void drain_link(byd_controller_t *c)
{
  if (c->link.poll_event) {
    byd_link_event_t event;
    for (unsigned i = 0; i < 32; ++i) {
      if (!c->link.poll_event(c->link.ctx, &event)) break;
    }
  }
  if (c->link.poll_notification) {
    uint8_t buf[BYD_NOTIFY_SLOT_LEN];
    size_t len = 0;
    for (unsigned i = 0; i < 32; ++i) {
      if (!c->link.poll_notification(c->link.ctx, buf, sizeof(buf), &len)) break;
    }
  }
}

static void route_event(byd_controller_t *c, const byd_link_event_t *event, int64_t now_ms)
{
  if (c->current_family == BYD_KEY_LEGACY) {
    byd_session_legacy_on_event(&c->legacy, event, now_ms);
  } else {
    byd_session_dk_on_event(&c->dk, event, now_ms);
  }
}

static void route_rx(byd_controller_t *c, const uint8_t *data, size_t len, int64_t now_ms)
{
  if (c->current_family == BYD_KEY_LEGACY) {
    byd_session_legacy_on_rx(&c->legacy, data, len, now_ms);
  } else {
    byd_session_dk_on_rx(&c->dk, data, len, now_ms);
  }
}

static bool session_step(byd_controller_t *c, const byd_session_env_t *env, int64_t now_ms)
{
  if (c->current_family == BYD_KEY_LEGACY) {
    return byd_session_legacy_step(&c->legacy, env, now_ms);
  }
  return byd_session_dk_step(&c->dk, env, now_ms);
}

static byd_state_t session_state(const byd_controller_t *c)
{
  if (c->current_family == BYD_KEY_LEGACY) return byd_session_legacy_state(&c->legacy);
  return byd_session_dk_state(&c->dk);
}

static void session_cancel(byd_controller_t *c)
{
  if (c->current_family == BYD_KEY_LEGACY) {
    byd_session_legacy_cancel(&c->legacy);
  } else {
    byd_session_dk_cancel(&c->dk);
  }
}

static void session_outcome(const byd_controller_t *c, byd_result_info_t *info)
{
  if (c->current_family == BYD_KEY_LEGACY) {
    info->result = c->legacy.result;
    info->reason = c->legacy.reason;
    info->reject_code = c->legacy.reject_code;
    info->verdict = c->legacy.verdict;
    info->lock_state = c->legacy.lock_info_valid
                           ? byd_lock_public_state(c->legacy.lock.view.lock)
                           : BYD_LOCK_UNKNOWN;
  } else {
    info->result = c->dk.result;
    info->reason = c->dk.reason;
    info->reject_code = c->dk.reject_code;
    info->verdict = c->dk.verdict;
    info->lock_state = c->dk.lock_info_valid ? byd_lock_public_state(c->dk.lock.view.lock)
                                             : BYD_LOCK_UNKNOWN;
  }
}

static bool session_lock_info(const byd_controller_t *c, uint32_t elapsed_ms, byd_lock_info_t *out)
{
  if (c->current_family == BYD_KEY_LEGACY) {
    return byd_session_legacy_lock_info(&c->legacy, elapsed_ms, out);
  }
  return byd_session_dk_lock_info(&c->dk, elapsed_ms, out);
}

static void finish_without_session(byd_controller_t *c, byd_result_t result, byd_reason_t reason,
                                   uint8_t code, int64_t now_ms)
{
  byd_result_info_t info;
  memset(&info, 0, sizeof(info));
  info.command = c->current.cmd;
  info.result = result;
  info.reason = reason;
  info.reject_code = code;
  info.elapsed_ms = 0;
  info.verdict = BYD_VERDICT_UNVERIFIED;
  info.lock_state = BYD_LOCK_UNKNOWN;
  info.ac_result = BYD_RESULT_OK;
  update_state(c, BYD_STATE_IDLE, now_ms);
  emit_progress(c, BYD_STAGE_DONE, now_ms);
  publish_result(c, &info, now_ms);
}

static byd_session_plan_t build_plan(const byd_request_t *req)
{
  byd_session_plan_t plan;
  memset(&plan, 0, sizeof(plan));
  if (!req || req->kind == BYD_TASK_LOCK_READ) return plan;  // cmd 0 = read-only
  plan.cmd = req->cmd;
  if (req->cmd == BYD_CMD_LOCK) {
    plan.lock_step_ms = req->lock.lock_step_ms;
    plan.retry_lock_41 = req->lock.retry_lock_41;
    if (req->lock.power_off) {
      plan.pre_cmd = req->lock.power_cmd ? req->lock.power_cmd : BYD_CMD_POWER_OFF;
    }
    if (req->lock.close_windows) {
      plan.post_cmd = req->lock.window_cmd ? req->lock.window_cmd : BYD_CMD_CLOSE_WINDOWS;
    }
  } else if (req->cmd == BYD_CMD_UNLOCK) {
    plan.ac_gate = req->unlock.ac_gate;
    plan.ac_gate_ctx = req->unlock.ac_gate_ctx;
    plan.ac_gate_wait_ms = req->unlock.ac_gate_wait_ms;
    if (req->unlock.ac_after) plan.post_cmd = BYD_CMD_AC_ON;
  }
  return plan;
}

static bool begin_current_task(byd_controller_t *c, int64_t now_ms)
{
  drain_link(c);

  byd_key_family_t family = select_family(c);
  if (family == BYD_KEY_NONE) {
    finish_without_session(c, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_NOT_CONFIGURED, 0, now_ms);
    return false;
  }
  if (c->current.kind == BYD_TASK_COMMAND && !byd_command_is_valid(c->current.cmd)) {
    finish_without_session(c, BYD_RESULT_CANCELLED, BYD_REASON_INVALID_ACTION, 0, now_ms);
    return false;
  }
  if (c->current.kind == BYD_TASK_LOCK_READ && c->current.cmd != 0) {
    finish_without_session(c, BYD_RESULT_CANCELLED, BYD_REASON_INVALID_ACTION, 0, now_ms);
    return false;
  }

  c->current_family = family;
  c->current_plan = build_plan(&c->current);
  c->active = true;
  if (family == BYD_KEY_LEGACY) {
    byd_session_legacy_init_plan(&c->legacy, &c->legacy_key, &c->current_plan, now_ms,
                                 c->task_deadline_ms);
  } else {
    byd_session_dk_init_plan(&c->dk, &c->dk_key, &c->current_plan, now_ms, c->task_deadline_ms);
  }
  c->state = BYD_STATE_IDLE;
  c->last_stage = BYD_STAGE_IDLE;
  update_state(c, BYD_STATE_CONNECTING, now_ms);
  return true;
}

static bool start_next_task(byd_controller_t *c, int64_t now_ms)
{
  if (c->q_count == 0) return false;
  byd_request_t req = c->queue[c->q_head];
  c->q_head = (uint8_t)((c->q_head + 1) % BYD_QUEUE_DEPTH);
  c->q_count--;
  c->current = req;
  c->task_start_ms = now_ms;
  c->task_deadline_ms =
      now_ms + (req.kind == BYD_TASK_LOCK_READ ? (int64_t)req.timeout_ms : BYD_SESSION_MS);
  c->cancel_requested = false;
  c->retry_backoff = false;
  c->retry_count = 0;
  c->retry_until_ms = 0;
  return begin_current_task(c, now_ms);
}

static bool should_retry_legacy(const byd_controller_t *c, const byd_result_info_t *info,
                                bool session_retryable, int64_t now_ms)
{
  if (c->current_family != BYD_KEY_LEGACY) return false;
  if (!session_retryable) return false;
  if (c->current.kind != BYD_TASK_COMMAND) return false;
  // Composite sequences never retry (single-command tasks only).
  if (c->current_plan.pre_cmd || c->current_plan.post_cmd) return false;
  if (info->result != BYD_RESULT_FAIL_BEFORE_TX) return false;
  if (c->retry_count >= BYD_RETRY_COUNT) return false;
  if (c->cancel_requested) return false;
  return now_ms < c->task_deadline_ms - BYD_CLOSE_RESERVE_MS - BYD_RETRY_MIN_BUDGET_MS;
}

static void finish_backoff_cancel(byd_controller_t *c, int64_t now_ms)
{
  byd_result_info_t info;
  memset(&info, 0, sizeof(info));
  info.command = c->current.kind == BYD_TASK_LOCK_READ ? 0 : c->current.cmd;
  info.result = BYD_RESULT_CANCELLED;
  info.reason = BYD_REASON_CANCELLED;
  info.elapsed_ms = now_ms >= c->task_start_ms ? (uint32_t)(now_ms - c->task_start_ms) : 0;
  info.verdict = BYD_VERDICT_UNVERIFIED;
  info.lock_state = BYD_LOCK_UNKNOWN;
  info.ac_result = BYD_RESULT_OK;
  c->retry_backoff = false;
  c->retry_count = 0;
  c->retry_until_ms = 0;
  c->cancel_requested = false;
  update_state(c, BYD_STATE_IDLE, now_ms);
  emit_progress(c, BYD_STAGE_DONE, now_ms);
  publish_result(c, &info, now_ms);
}

void byd_controller_poll(byd_controller_t *c)
{
  if (!c || c->in_poll) return;
  c->in_poll = true;
  int64_t now_ms = byd_port_now_ms();

  if (c->retry_backoff) {
    if (c->cancel_requested) {
      finish_backoff_cancel(c, now_ms);
      c->in_poll = false;
      return;
    }
    if (now_ms < c->retry_until_ms) {
      c->in_poll = false;
      return;
    }
    c->retry_backoff = false;
    c->retry_count++;
    if (!begin_current_task(c, now_ms)) {
      c->in_poll = false;
      return;
    }
  } else if (!c->active) {
    if (!start_next_task(c, now_ms)) {
      c->in_poll = false;
      return;
    }
  }

  if (c->active) {
    if (c->link.poll_event) {
      byd_link_event_t event;
      for (unsigned i = 0; i < 32; ++i) {
        if (!c->link.poll_event(c->link.ctx, &event)) break;
        if (event.at_ms == 0) event.at_ms = now_ms;
        route_event(c, &event, now_ms);
      }
    }
    if (c->link.poll_notification) {
      uint8_t buf[BYD_NOTIFY_SLOT_LEN];
      size_t len = 0;
      for (unsigned i = 0; i < 32; ++i) {
        if (!c->link.poll_notification(c->link.ctx, buf, sizeof(buf), &len)) break;
        if (c->callbacks.on_data) c->callbacks.on_data(buf, len, c->callbacks.ctx);
        route_rx(c, buf, len, now_ms);
      }
    }

    if (c->cancel_requested) {
      session_cancel(c);
    }

    byd_session_env_t env;
    env.link = &c->link;
    env.tx_gate = c->tx_gate;
    env.tx_gate_ctx = c->tx_gate_ctx;
    env.gatt_cache = c->gatt_cache_set ? &c->gatt_cache : NULL;
    bool done = session_step(c, &env, now_ms);
    byd_state_t state = session_state(c);
    if (!done) update_state(c, state, now_ms);

    if (done) {
      byd_result_info_t info;
      memset(&info, 0, sizeof(info));
      info.command = c->current.kind == BYD_TASK_LOCK_READ ? 0 : c->current.cmd;
      session_outcome(c, &info);
      info.elapsed_ms = now_ms >= c->task_start_ms ? (uint32_t)(now_ms - c->task_start_ms) : 0;
      bool legacy_session = c->current_family == BYD_KEY_LEGACY;
      bool session_retryable = legacy_session && c->legacy.retryable;
      info.ac_attempted = legacy_session ? c->legacy.ac_attempted : c->dk.ac_attempted;
      info.ac_result = legacy_session ? c->legacy.ac_result : c->dk.ac_result;
      info.cached = legacy_session ? c->legacy.cached : c->dk.cached;
      info.preconnected = false;

      bool retry = should_retry_legacy(c, &info, session_retryable, now_ms);

      byd_lock_info_t lock_info;
      bool has_lock_info = session_lock_info(c, info.elapsed_ms, &lock_info);

      if (legacy_session) {
        byd_session_legacy_release(&c->legacy);
      } else {
        byd_session_dk_release(&c->dk);
      }
      c->active = false;
      c->cancel_requested = false;
      if (retry) {
        c->retry_backoff = true;
        c->retry_until_ms = now_ms + BYD_RETRY_DELAY_MS;
        update_state(c, BYD_STATE_RETRY_BACKOFF, now_ms);
      } else {
        c->retry_backoff = false;
        c->retry_count = 0;
        update_state(c, BYD_STATE_IDLE, now_ms);
        emit_progress(c, BYD_STAGE_DONE, now_ms);
        publish_result(c, &info, now_ms);
        if (has_lock_info) {
          c->last_lock = lock_info;
          c->has_lock = true;
          if (c->callbacks.on_lock_state) {
            c->callbacks.on_lock_state(&c->last_lock, c->callbacks.ctx);
          }
        }
      }
    }
  }

  c->in_poll = false;
}

void byd_controller_cancel(byd_controller_t *c)
{
  if (!c) return;
  // Drop queued requests that have not started.
  c->q_head = 0;
  c->q_count = 0;
  if (c->active || c->retry_backoff) c->cancel_requested = true;
}

bool byd_controller_busy(const byd_controller_t *c)
{
  return c && (c->active || c->retry_backoff || c->q_count > 0);
}

byd_state_t byd_controller_state(const byd_controller_t *c)
{
  return c ? c->state : BYD_STATE_IDLE;
}

bool byd_controller_take_result(byd_controller_t *c, byd_result_info_t *out)
{
  if (!c || !out || !c->has_result) return false;
  *out = c->last_result;
  c->has_result = false;
  return true;
}

void byd_controller_clear_result(byd_controller_t *c)
{
  if (!c) return;
  c->has_result = false;
}

bool byd_controller_last_lock_state(const byd_controller_t *c, byd_lock_info_t *out)
{
  if (!c || !out || !c->has_lock) return false;
  *out = c->last_lock;
  return true;
}
