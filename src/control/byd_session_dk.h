#pragma once

// DK (new digital key) session state machine: connect -> discover -> subscribe
// -> authenticate (D5 wake, D6 exchange, D8 auth) -> control E5 -> wait 0x24
// -> close. Driven entirely by step(env, now); never blocks.

#include "byd_lock_state.h"
#include "byd_session_common.h"
#include "protocol/byd_dk_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  BYD_DK_ST_CONNECT = 0,
  BYD_DK_ST_DISCOVER,
  BYD_DK_ST_SUBSCRIBE,
  BYD_DK_ST_AUTH_D5_SEND,
  BYD_DK_ST_DELAY,
  BYD_DK_ST_AUTH_D6_SEND,
  BYD_DK_ST_AUTH_WAIT_D6,
  BYD_DK_ST_AUTH_D8_SEND,
  BYD_DK_ST_AUTH_WAIT_D8,
  BYD_DK_ST_CONTROL_SEND,
  BYD_DK_ST_WAIT_WRITE,
  BYD_DK_ST_WAIT_ACK,
  BYD_DK_ST_VERIFY_DELAY,
  BYD_DK_ST_VERIFY_GATE,
  BYD_DK_ST_VERIFY_LISTEN,
  BYD_DK_ST_SEQUENCE_WAIT,
  BYD_DK_ST_RETRY_41_WAIT,
  BYD_DK_ST_AC_GATE,
  BYD_DK_ST_CLOSE,
  BYD_DK_ST_DONE,
} byd_dk_state_t;

typedef struct {
  byd_dk_key_t key;
  uint8_t cmd;
  int64_t task_deadline_ms;
  int64_t work_deadline_ms;

  byd_dk_state_t state;
  byd_result_t result;
  byd_reason_t reason;
  uint8_t reject_code;
  bool done;

  bool req_sent;
  int64_t wait_deadline_ms;

  bool delay_armed;
  int64_t delay_until_ms;
  int64_t delay_ms;
  byd_dk_state_t delay_next_state;
  byd_reason_t delay_fail_reason;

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

  bool write_pending;
  uint8_t write_frame[BYD_FRAME_LEN];
  uint8_t write_len;
  int64_t write_deadline_ms;
  int64_t write_started_at_ms;
  bool write_is_control;
  byd_dk_state_t write_next_state;
  byd_reason_t write_fail_reason;
  int64_t sent_at_ms;
  int64_t wait_timeout_ms;
  bool reply_earliest_use_sent;
  int64_t reply_earliest_ms;

  // DK crypto session (iv, keys, counter).
  byd_dk_session_t dk;

  // Pending control outcome while verifying lock state.
  byd_result_t pending_result;
  byd_reason_t pending_reason;
  uint8_t pending_code;

  // Composite sequence state.
  uint8_t plan_pre;
  uint8_t plan_post;
  uint8_t step;
  uint8_t step_cmd;
  bool cancel_after_tx;
  uint8_t seq_next_step;
  int64_t seq_wait_until_ms;
  uint8_t control_steps_started;
  bool rebuild_used;
  bool rebuild_resume;

  // Unlock follow-up (AC) outcome.
  bool ac_attempted;
  byd_result_t ac_result;
  byd_ac_gate_fn ac_gate;
  void *ac_gate_ctx;
  int64_t ac_gate_wait_ms;
  int64_t ac_gate_deadline_ms;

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
  bool reused_link;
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

  bool close_started;
  int64_t close_deadline_ms;

  byd_dk_reassembler_t rx;
  byd_reply_ring_t replies;
  int64_t rx_now_ms;
} byd_session_dk_t;

void byd_session_dk_init(byd_session_dk_t *s, const byd_dk_key_t *key, uint8_t cmd,
                         int64_t now_ms, int64_t task_deadline_ms);
void byd_session_dk_init_plan(byd_session_dk_t *s, const byd_dk_key_t *key,
                              const byd_session_plan_t *plan, int64_t now_ms,
                              int64_t task_deadline_ms);
void byd_session_dk_on_event(byd_session_dk_t *s, const byd_link_event_t *event, int64_t now_ms);
void byd_session_dk_on_rx(byd_session_dk_t *s, const uint8_t *data, size_t len, int64_t now_ms);
bool byd_session_dk_step(byd_session_dk_t *s, const byd_session_env_t *env, int64_t now_ms);

byd_state_t byd_session_dk_state(const byd_session_dk_t *s);
bool byd_session_dk_can_cancel(const byd_session_dk_t *s);
void byd_session_dk_cancel(byd_session_dk_t *s);
void byd_session_dk_release(byd_session_dk_t *s);
bool byd_session_dk_lock_info(const byd_session_dk_t *s, uint32_t elapsed_ms, byd_lock_info_t *out);

#ifdef __cplusplus
}
#endif
