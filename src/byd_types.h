#pragma once

// Public types of BydControl (result model, commands, keys, options,
// callbacks). Pure C, no platform headers.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "byd_config.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------
// Key family and commands
// ---------------------------------------------------------------------------

typedef enum {
  BYD_KEY_NONE = 0,
  BYD_KEY_LEGACY = 1,
  BYD_KEY_DK = 2,
} byd_key_family_t;

typedef enum {
  BYD_CMD_AC_ON = 0x03,
  BYD_CMD_UNLOCK = 0x05,
  BYD_CMD_OPEN_TRUNK = 0x06,
  BYD_CMD_LOCK = 0x07,
  BYD_CMD_POWER_OFF = 0x08,
  BYD_CMD_POWER_OFF_ALT = 0x09,
  BYD_CMD_CLOSE_WINDOWS_ALT = 0x0b,
  BYD_CMD_CLOSE_WINDOWS = 0x0c,
} byd_command_t;

static inline bool byd_command_is_unlock(uint8_t cmd)
{
  return cmd == BYD_CMD_UNLOCK;
}

static inline bool byd_command_is_power(uint8_t cmd)
{
  return cmd == BYD_CMD_POWER_OFF || cmd == BYD_CMD_POWER_OFF_ALT;
}

static inline bool byd_command_is_window(uint8_t cmd)
{
  return cmd == BYD_CMD_CLOSE_WINDOWS || cmd == BYD_CMD_CLOSE_WINDOWS_ALT;
}

static inline bool byd_command_is_trunk(uint8_t cmd)
{
  return cmd == BYD_CMD_OPEN_TRUNK;
}

static inline bool byd_command_is_extra(uint8_t cmd)
{
  return cmd == BYD_CMD_AC_ON || byd_command_is_trunk(cmd) || byd_command_is_power(cmd) ||
         byd_command_is_window(cmd);
}

static inline bool byd_command_is_valid(uint8_t cmd)
{
  return cmd == BYD_CMD_LOCK || cmd == BYD_CMD_UNLOCK || byd_command_is_extra(cmd);
}

// ---------------------------------------------------------------------------
// Result model
// ---------------------------------------------------------------------------

typedef enum {
  BYD_RESULT_OK = 0,            // Matching control reply with status 1 (car accepted)
  BYD_RESULT_FAIL_BEFORE_TX,    // Nothing was submitted to the stack; safe to retry
  BYD_RESULT_TX_NO_ACK,         // Possibly sent, no valid reply; never auto-retry
  BYD_RESULT_REJECTED,          // Car replied but rejected the command
  BYD_RESULT_AUTH_REJECTED,     // Authentication was rejected by the car
  BYD_RESULT_CANCELLED,         // Cancelled before TX or denied by the host gate
} byd_result_t;

typedef enum {
  BYD_REASON_NONE = 0,
  // Configuration and parameters
  BYD_REASON_INVALID_ACTION,
  BYD_REASON_INVALID_KEY,
  BYD_REASON_NOT_CONFIGURED,
  BYD_REASON_QUEUE_FULL,
  BYD_REASON_BUSY,
  BYD_REASON_RADIO_BUSY,
  // Link
  BYD_REASON_CONNECT_FAILED,
  BYD_REASON_CONNECT_TIMEOUT,
  BYD_REASON_DISCOVER_FAILED,
  BYD_REASON_SUBSCRIBE_FAILED,
  BYD_REASON_LINK_UNAVAILABLE,
  BYD_REASON_DISCONNECT_TIMEOUT,
  // Authentication
  BYD_REASON_VERSION_INVALID,
  BYD_REASON_KA_INVALID,
  BYD_REASON_SEED_INVALID,
  BYD_REASON_AUTH_WRITE_FAILED,
  BYD_REASON_AUTH_TIMEOUT,
  BYD_REASON_AUTH_REJECTED,
  // Send and reply
  BYD_REASON_WRITE_FAILED,
  BYD_REASON_NO_ACK,
  BYD_REASON_ACK_REJECTED,
  BYD_REASON_ACK_TIMEOUT,
  // Lock state and gating
  BYD_REASON_STATUS_CONFIRMED,
  BYD_REASON_STATUS_MISMATCH,
  BYD_REASON_ACK_ONLY,
  BYD_REASON_HOOK_DENIED,
  BYD_REASON_CANCELLED,
  // Other
  BYD_REASON_INVALID_FRAME,
  BYD_REASON_UNKNOWN,
} byd_reason_t;

typedef enum {
  BYD_LOCK_UNKNOWN = 0,
  BYD_LOCK_UNLOCKED = 1,
  BYD_LOCK_LOCKED = 2,
} byd_lock_state_t;

typedef enum {
  BYD_VERDICT_UNVERIFIED = 0,
  BYD_VERDICT_MATCH = 1,
  BYD_VERDICT_OPPOSITE = 2,
} byd_lock_verdict_t;

typedef enum {
  BYD_ACCEPT_ACCEPTED = 0,
  BYD_ACCEPT_BUSY,
  BYD_ACCEPT_QUEUE_FULL,
  BYD_ACCEPT_INVALID_ARG,
  BYD_ACCEPT_NOT_CONFIGURED,
} byd_accept_t;

typedef enum {
  BYD_STATE_IDLE = 0,
  BYD_STATE_CONNECTING,
  BYD_STATE_DISCOVERING,
  BYD_STATE_SUBSCRIBING,
  BYD_STATE_AUTHENTICATING,
  BYD_STATE_SENDING,
  BYD_STATE_WAITING_ACK,
  BYD_STATE_VERIFYING_LOCK,
  BYD_STATE_SEQUENCE_WAIT,
  BYD_STATE_RETRY_BACKOFF,
  BYD_STATE_CLOSING,
} byd_state_t;

typedef enum {
  BYD_STAGE_IDLE = 0,
  BYD_STAGE_CONNECT,
  BYD_STAGE_DISCOVER,
  BYD_STAGE_SUBSCRIBE,
  BYD_STAGE_AUTH,
  BYD_STAGE_SEND,
  BYD_STAGE_WAIT_ACK,
  BYD_STAGE_VERIFY,
  BYD_STAGE_SEQUENCE_WAIT,
  BYD_STAGE_RETRY_BACKOFF,
  BYD_STAGE_CLOSE,
  BYD_STAGE_DONE,
} byd_stage_t;

// ---------------------------------------------------------------------------
// Keys and options
// ---------------------------------------------------------------------------

typedef struct {
  uint8_t mac[BYD_MAC_LEN];            // Display order: AA:BB:CC:DD:EE:FF
  uint8_t addr_type;                   // 0 public, 1 random
  uint8_t uid[BYD_LEGACY_UID_LEN];     // ASCII digits
  char pwd[BYD_LEGACY_PWD_HEX_LEN + 1]; // 28 ASCII hex chars + NUL (14 bytes decoded)
} byd_legacy_key_t;

typedef struct {
  uint8_t mac[BYD_MAC_LEN];            // Display order
  uint8_t addr_type;                   // 0 public, 1 random
  uint8_t key_slot;
  uint8_t dk[BYD_DK_MAX_LEN];
  uint8_t dk_len;                      // 1..32
} byd_dk_key_t;

// GATT handle cache hook. Storage belongs to the host; the library never
// persists it. Key is family + address type + MAC (display order).
typedef struct {
  uint16_t tx_handle;
  uint16_t rx_handle;
  uint16_t cccd_handle;
} byd_gatt_handles_t;

typedef struct {
  byd_key_family_t family;
  uint8_t addr_type;
  uint8_t mac[BYD_MAC_LEN];
} byd_gatt_key_t;

typedef struct {
  void *ctx;
  bool (*load)(void *ctx, const byd_gatt_key_t *key, byd_gatt_handles_t *out);
  void (*store)(void *ctx, const byd_gatt_key_t *key, const byd_gatt_handles_t *handles);
  void (*invalidate)(void *ctx, const byd_gatt_key_t *key);
} byd_gatt_cache_ops_t;

// Optional pre-send gate for the automatic AC follow-up. Polled by the
// session before writing AC_ON; WAIT keeps polling until ac_gate_wait_ms or
// the task deadline. Not called when ac_gate is NULL.
typedef enum {
  BYD_AC_GATE_ALLOW = 0,
  BYD_AC_GATE_DENY = 1,
  BYD_AC_GATE_WAIT = 2,
} byd_ac_gate_result_t;

typedef byd_ac_gate_result_t (*byd_ac_gate_fn)(void *ctx, int64_t deadline_ms);

typedef struct {
  bool ac_after;                       // Unlock follow-up (phase 3)
  byd_ac_gate_fn ac_gate;              // NULL = send AC immediately after unlock verify
  void *ac_gate_ctx;
  uint32_t ac_gate_wait_ms;            // 0 = evaluate once (WAIT counts as DENY)
} byd_unlock_options_t;

typedef struct {
  bool power_off;                      // Composite sequence (phase 3)
  bool close_windows;
  uint8_t power_cmd;                   // 0 = default 0x08, else 0x08/0x09
  uint8_t window_cmd;                  // 0 = default 0x0C, else 0x0C/0x0B
  // Delay between composite lock steps in milliseconds (0..BYD_LOCK_STEP_MAX_MS).
  // 0 = no extra wait; steps still wait for the reply and lock verification.
  uint16_t lock_step_ms;
  // Automatic/BOOT lock only: after a 0x41 rejection, verify the lock state
  // and retry the lock once on the same connection (1 s minimum delay).
  bool retry_lock_41;
} byd_lock_options_t;

// ---------------------------------------------------------------------------
// Results, progress, callbacks
// ---------------------------------------------------------------------------

typedef struct {
  uint8_t command;
  byd_result_t result;
  byd_reason_t reason;
  uint8_t reject_code;
  uint32_t elapsed_ms;
  byd_lock_verdict_t verdict;
  byd_lock_state_t lock_state;
  bool ac_attempted;
  byd_result_t ac_result;
  bool cached;
  bool preconnected;
} byd_result_info_t;

typedef struct {
  byd_lock_state_t state;
  bool valid;
  bool stable;
  byd_reason_t reason;
  uint32_t elapsed_ms;
  uint16_t reports;
  uint16_t ignored;
} byd_lock_info_t;

typedef struct {
  byd_stage_t stage;
  uint32_t elapsed_ms;
} byd_progress_t;

typedef struct {
  void *ctx;
  void (*on_result)(const byd_result_info_t *info, void *ctx);
  void (*on_lock_state)(const byd_lock_info_t *info, void *ctx);
  void (*on_progress)(const byd_progress_t *progress, void *ctx);
  void (*on_data)(const uint8_t *data, size_t len, void *ctx);
  void (*on_log)(int level, const char *tag, const char *msg, void *ctx);
} byd_callbacks_t;

// Host gate called before every control frame is built. Returning false makes
// the task finish with BYD_RESULT_CANCELLED / BYD_REASON_HOOK_DENIED.
typedef bool (*byd_tx_gate_fn)(uint8_t cmd, void *ctx);

#ifdef __cplusplus
}
#endif
