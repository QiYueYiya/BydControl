#pragma once

// Shared helpers for the Legacy and DK session state machines.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "byd_config.h"
#include "byd_types.h"
#include "port/byd_link_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BYD_REPLY_RING_DEPTH 8

typedef struct {
  uint8_t data[BYD_DK_PAYLOAD_LEN];  // 15 Legacy payload bytes or 16 DK payload bytes
  uint8_t len;
  int64_t at_ms;
} byd_reply_t;

typedef struct {
  byd_reply_t slots[BYD_REPLY_RING_DEPTH];
  uint8_t count;
} byd_reply_ring_t;

typedef struct {
  const byd_link_ops_t *link;
  bool (*tx_gate)(uint8_t cmd, void *ctx);
  void *tx_gate_ctx;
  const byd_gatt_cache_ops_t *gatt_cache;
} byd_session_env_t;

typedef enum {
  BYD_STEP_NONE = 0,
  BYD_STEP_PRE = 1,      // Optional command before the primary command (power off)
  BYD_STEP_PRIMARY = 2,  // Main command; its outcome is the task result
  BYD_STEP_POST = 3,     // Optional follow-up (windows / AC); never replaces the main result
} byd_step_t;

typedef struct {
  uint8_t cmd;       // Primary command; 0 = read-only lock state request
  uint8_t pre_cmd;   // 0 = none
  uint8_t post_cmd;  // 0 = none
  uint16_t lock_step_ms;  // Composite lock inter-step delay; 0 = none
  bool retry_lock_41;     // Allow one verified retry after a 0x41 lock reject
  byd_ac_gate_fn ac_gate;  // Optional gate before AC follow-up
  void *ac_gate_ctx;
  uint32_t ac_gate_wait_ms;
} byd_session_plan_t;

static inline int64_t byd_deadline_min(int64_t a, int64_t b)
{
  return a < b ? a : b;
}

bool byd_gatt_cache_lookup(const byd_gatt_cache_ops_t *ops, const byd_gatt_key_t *key,
                           byd_gatt_handles_t *out);
void byd_gatt_cache_save(const byd_gatt_cache_ops_t *ops, const byd_gatt_key_t *key,
                         const byd_gatt_handles_t *handles);
void byd_gatt_cache_drop(const byd_gatt_cache_ops_t *ops, const byd_gatt_key_t *key);

void byd_reply_ring_clear(byd_reply_ring_t *ring);
void byd_reply_ring_push(byd_reply_ring_t *ring, const uint8_t *data, size_t len, int64_t at_ms);

// Removes and returns the oldest reply whose first byte equals `type` and
// whose arrival time lies in [earliest, latest] (mirrors the firmware
// wait_event arrival window). Matching entries outside the window are
// dropped. Non-matching entries stay in the ring.
bool byd_reply_ring_take(byd_reply_ring_t *ring, uint8_t type, int64_t earliest, int64_t latest,
                         byd_reply_t *out);

// Discards all notifications currently queued in the adapter.
void byd_session_drain_notifications(const byd_link_ops_t *link);

#ifdef __cplusplus
}
#endif
