#pragma once

// Legacy (old key) session state machine: connect -> discover -> subscribe ->
// authenticate (wake x2, version, KA, UID/PWD) -> control E5 -> wait 0x24 ->
// close. Driven entirely by step(env, now); never blocks.

#include "byd_lock_state.h"
#include "byd_session_common.h"
#include "protocol/byd_legacy_crypto.h"
#include "protocol/byd_legacy_frames.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  BYD_LEGACY_ST_CONNECT = 0,
  BYD_LEGACY_ST_DISCOVER,
  BYD_LEGACY_ST_SUBSCRIBE,
  BYD_LEGACY_ST_AUTH_WAKE_SEND,
  BYD_LEGACY_ST_DELAY,
  BYD_LEGACY_ST_AUTH_VERSION_SEND,
  BYD_LEGACY_ST_AUTH_WAIT_VERSION,
  BYD_LEGACY_ST_AUTH_KA_SEND,
  BYD_LEGACY_ST_AUTH_WAIT_KA,
  BYD_LEGACY_ST_AUTH_SEED,
  BYD_LEGACY_ST_AUTH_UID_SEND,
  BYD_LEGACY_ST_AUTH_PWD_SEND,
  BYD_LEGACY_ST_AUTH_WAIT_AUTH,
  BYD_LEGACY_ST_CONTROL_SEND,
  BYD_LEGACY_ST_WAIT_WRITE,
  BYD_LEGACY_ST_WAIT_ACK,
  BYD_LEGACY_ST_ACK_GUARD,
  BYD_LEGACY_ST_VERIFY_DELAY,
  BYD_LEGACY_ST_VERIFY_GATE,
  BYD_LEGACY_ST_VERIFY_LISTEN,
  BYD_LEGACY_ST_SEQUENCE_WAIT,
  BYD_LEGACY_ST_RETRY_41_WAIT,
  BYD_LEGACY_ST_AC_GATE,
  BYD_LEGACY_ST_CLOSE,
  BYD_LEGACY_ST_DONE,
} byd_legacy_state_t;

typedef struct {
  byd_legacy_key_t key;
  uint8_t pwd14[BYD_LEGACY_PWD_LEN];   // decoded from key.pwd at session init
  uint8_t cmd;
  int64_t task_deadline_ms;
  int64_t work_deadline_ms;

  byd_legacy_state_t state;
  byd_result_t result;
  byd_reason_t reason;
  uint8_t reject_code;
  bool done;

  // Per-wait request tracking.
  bool req_sent;
  int64_t wait_deadline_ms;

  // Generic non-blocking delay (auth pacing and ack guard).
  bool delay_armed;
  int64_t delay_until_ms;
  int64_t delay_ms;
  byd_legacy_state_t delay_next_state;
  byd_reason_t delay_fail_reason;

  // Latched link events, consumed by step().
  bool ev_link_up;
  int32_t ev_link_up_status;
  uint8_t ev_link_up_conn;
  bool ev_link_down;
  int32_t ev_link_down_status;
  bool ev_discovered;
  int32_t ev_discovered_status;
  uint16_t ev_tx_handle;
  uint16_t ev_rx_handle;
  uint16_t ev_cccd_handle;
  bool ev_subscribed;
  int32_t ev_subscribed_status;
  bool ev_write_done;
  int32_t ev_write_status;
  bool ev_write_may_have_sent;
  int64_t ev_write_at_ms;
  bool ev_adapter_error;
  int32_t ev_adapter_status;

  uint8_t conn;
  bool connect_started;
  bool link_established;
  bool control_write_issued;
  uint16_t tx_handle;
  uint16_t rx_handle;
  uint16_t cccd_handle;

  // Generic write transaction.
  bool write_pending;
  uint8_t write_frame[BYD_FRAME_LEN];
  uint8_t write_len;
  int64_t write_deadline_ms;
  int64_t write_started_at_ms;
  bool write_is_control;
  byd_legacy_state_t write_next_state;
  byd_reason_t write_fail_reason;
  int64_t sent_at_ms;
  int64_t wait_timeout_ms;
  bool reply_earliest_use_sent;
  int64_t reply_earliest_ms;

  // Legacy authentication state.
  uint8_t seed[BYD_LEGACY_SEED_LEN];
  uint16_t g2;
  uint8_t wake_left;
  int64_t auth_started_ms;
  int64_t pwd_sent_ms;
  uint16_t counter;

  // Post-ack result waiting for the 40 ms guard (non-lock commands) or for
  // lock-state verification (lock/unlock).
  byd_result_t pending_result;
  byd_reason_t pending_reason;
  uint8_t pending_code;
  int64_t guard_until_ms;

  // Step outcome waiting for the 40 ms guard after the receipt.
  byd_result_t guard_result;
  byd_reason_t guard_reason;
  uint8_t guard_code;

  // Composite sequence state.
  uint8_t plan_pre;
  uint8_t plan_post;
  uint8_t step;
  uint8_t step_cmd;
  bool cancel_after_tx;
  uint8_t seq_next_step;
  int64_t seq_wait_until_ms;
  uint8_t control_steps_started;

  // Unlock follow-up (AC) outcome.
  bool ac_attempted;
  byd_result_t ac_result;
  byd_ac_gate_fn ac_gate;
  void *ac_gate_ctx;
  int64_t ac_gate_wait_ms;
  int64_t ac_gate_deadline_ms;

  // Retry eligibility for pre-TX link failures (single-command tasks).
  bool retryable;

  // 0x41 lock rejection retry state.
  uint16_t lock_step_ms;
  bool retry_41_enabled;
  bool lock_retry_active;
  bool lock_retry_done;
  int64_t lock_reject_at_ms;
  int64_t lock_retry_at_ms;

  // GATT handle cache.
  bool cached;
  bool cache_saved;
  const byd_gatt_cache_ops_t *gatt_cache;
  byd_gatt_key_t cache_key;

  // Read-only lock state request (cmd == 0).
  bool read_only;

  // Lock state observation and verification.
  bool auth_ready;
  int64_t auth_at_ms;
  uintptr_t link_id;
  byd_lock_tracker_t lock;
  byd_lock_verdict_t verdict;
  bool lock_info_valid;
  bool lock_finalized;
  bool lock_stable;
  byd_reason_t lock_reason;
  int64_t verify_after_ms;
  int64_t verify_limit_ms;
  int64_t verify_delay_until_ms;

  // Close.
  bool close_started;
  int64_t close_deadline_ms;

  // Protocol state.
  byd_legacy_rx_t rx;
  byd_reply_ring_t replies;
  int64_t rx_now_ms;
} byd_session_legacy_t;

void byd_session_legacy_init(byd_session_legacy_t *s, const byd_legacy_key_t *key, uint8_t cmd,
                             int64_t now_ms, int64_t task_deadline_ms);
void byd_session_legacy_init_plan(byd_session_legacy_t *s, const byd_legacy_key_t *key,
                                  const byd_session_plan_t *plan, int64_t now_ms,
                                  int64_t task_deadline_ms);
void byd_session_legacy_on_event(byd_session_legacy_t *s, const byd_link_event_t *event, int64_t now_ms);
void byd_session_legacy_on_rx(byd_session_legacy_t *s, const uint8_t *data, size_t len, int64_t now_ms);

// Advances the state machine. Returns true when the session is fully closed
// and the outcome in s->result / s->reason / s->reject_code is final.
bool byd_session_legacy_step(byd_session_legacy_t *s, const byd_session_env_t *env, int64_t now_ms);

byd_state_t byd_session_legacy_state(const byd_session_legacy_t *s);
bool byd_session_legacy_can_cancel(const byd_session_legacy_t *s);
void byd_session_legacy_cancel(byd_session_legacy_t *s);
void byd_session_legacy_release(byd_session_legacy_t *s);

// Fills lock-state information when this session performed a verification or
// was a read-only request. Returns false otherwise.
bool byd_session_legacy_lock_info(const byd_session_legacy_t *s, uint32_t elapsed_ms,
                                  byd_lock_info_t *out);

#ifdef __cplusplus
}
#endif
