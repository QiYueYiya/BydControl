#pragma once

// Portable controller: request queue, single-task mutual exclusion, session
// dispatch (Legacy / DK), cancellation, result delivery. Driven by poll(); no
// blocking, no dynamic allocation, no RTOS or platform headers.

#include "byd_session_dk.h"
#include "byd_session_legacy.h"
#include "byd_types.h"
#include "port/byd_link_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  BYD_TASK_NONE = 0,
  BYD_TASK_COMMAND = 1,
  BYD_TASK_LOCK_READ = 2,  // phase 3
} byd_task_kind_t;

typedef struct {
  byd_task_kind_t kind;
  uint8_t cmd;
  byd_unlock_options_t unlock;
  byd_lock_options_t lock;
  uint32_t timeout_ms;
} byd_request_t;

typedef struct {
  byd_link_ops_t link;
  byd_callbacks_t callbacks;
  bool begun;

  bool legacy_configured;
  bool dk_configured;
  byd_legacy_key_t legacy_key;
  byd_dk_key_t dk_key;
  byd_key_family_t preferred;

  bool (*tx_gate)(uint8_t cmd, void *ctx);
  void *tx_gate_ctx;

  bool gatt_cache_set;
  byd_gatt_cache_ops_t gatt_cache;

  byd_request_t queue[BYD_QUEUE_DEPTH];
  uint8_t q_head;
  uint8_t q_count;

  bool active;
  byd_request_t current;
  byd_session_plan_t current_plan;
  byd_key_family_t current_family;
  int64_t task_start_ms;
  int64_t task_deadline_ms;
  bool cancel_requested;
  bool retry_backoff;
  uint8_t retry_count;
  int64_t retry_until_ms;

  byd_session_legacy_t legacy;
  byd_session_dk_t dk;

  byd_state_t state;
  byd_stage_t last_stage;

  byd_result_info_t last_result;
  bool has_result;
  byd_lock_info_t last_lock;
  bool has_lock;

  bool in_poll;
} byd_controller_t;

void byd_controller_init(byd_controller_t *c, const byd_link_ops_t *link,
                         const byd_callbacks_t *callbacks);
bool byd_controller_begin(byd_controller_t *c);
void byd_controller_end(byd_controller_t *c);

bool byd_controller_set_legacy_key(byd_controller_t *c, const byd_legacy_key_t *key);
bool byd_controller_set_dk_key(byd_controller_t *c, const byd_dk_key_t *key);
void byd_controller_clear_keys(byd_controller_t *c);
void byd_controller_set_preferred_family(byd_controller_t *c, byd_key_family_t family);
void byd_controller_set_callbacks(byd_controller_t *c, const byd_callbacks_t *callbacks);
void byd_controller_set_tx_gate(byd_controller_t *c, byd_tx_gate_fn gate, void *ctx);
void byd_controller_set_gatt_cache(byd_controller_t *c, const byd_gatt_cache_ops_t *cache);

byd_accept_t byd_controller_submit(byd_controller_t *c, const byd_request_t *request);
byd_accept_t byd_controller_unlock(byd_controller_t *c, const byd_unlock_options_t *opt);
byd_accept_t byd_controller_lock(byd_controller_t *c, const byd_lock_options_t *opt);
byd_accept_t byd_controller_ac_on(byd_controller_t *c);
byd_accept_t byd_controller_open_trunk(byd_controller_t *c);
byd_accept_t byd_controller_power_off(byd_controller_t *c);
byd_accept_t byd_controller_close_windows(byd_controller_t *c);
byd_accept_t byd_controller_request_lock_state(byd_controller_t *c, uint32_t timeout_ms);

void byd_controller_poll(byd_controller_t *c);
void byd_controller_cancel(byd_controller_t *c);

bool byd_controller_busy(const byd_controller_t *c);
byd_state_t byd_controller_state(const byd_controller_t *c);
bool byd_controller_take_result(byd_controller_t *c, byd_result_info_t *out);
void byd_controller_clear_result(byd_controller_t *c);
bool byd_controller_last_lock_state(const byd_controller_t *c, byd_lock_info_t *out);

#ifdef __cplusplus
}
#endif
