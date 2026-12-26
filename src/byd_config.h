#pragma once

// BydControl compile-time configuration.
// Defaults mirror the reference firmware (firmware/pppos-probe/main) and are
// intentionally exposed here so tests and ports share one source of truth.

// ---------------------------------------------------------------------------
// Library version
// ---------------------------------------------------------------------------

#define BYD_CONTROL_VERSION_MAJOR 1
#define BYD_CONTROL_VERSION_MINOR 0
#define BYD_CONTROL_VERSION_PATCH 0
#define BYD_CONTROL_VERSION_STRING "1.0.0"

// ---------------------------------------------------------------------------
// Session, link and stage timeouts (milliseconds)
// ---------------------------------------------------------------------------

#define BYD_SESSION_MS 15000
#define BYD_CLOSE_RESERVE_MS 250
#define BYD_CLOSE_MAX_MS 2400
#define BYD_CONNECT_MS 6000
#define BYD_DISCOVER_MS 6000
#define BYD_REPLY_MS 2500
#define BYD_HOST_WRITE_MS 250

// ---------------------------------------------------------------------------
// Legacy exchange pacing (milliseconds)
// ---------------------------------------------------------------------------

#define BYD_LEGACY_WAKE_COUNT 2
#define BYD_LEGACY_WAKE_GAP_MS 200
#define BYD_LEGACY_STEP_GAP_MS 60
#define BYD_LEGACY_GUARD_MS 40

// ---------------------------------------------------------------------------
// DK exchange pacing (milliseconds)
// ---------------------------------------------------------------------------

#define BYD_DK_WAKE_GAP_MS 200
#define BYD_DK_AUTH_GAP_MS 180
#define BYD_DK_D6_TIMEOUT_MS 5000
#define BYD_DK_D8_TIMEOUT_MS 5000
#define BYD_DK_CTRL_ACK_MS 3000

// ---------------------------------------------------------------------------
// Lock state reports and verification (milliseconds)
// ---------------------------------------------------------------------------

#define BYD_LOCK_FRESH_MS 5000
#define BYD_LOCK_STABLE_MS 100
#define BYD_LOCK_PAIR_MS 1600
#define BYD_LOCK_VERIFY_MS 3200
#define BYD_LOCK_SUBSCRIBE_DELAY_MS 65
#define BYD_LOCK_SUBSCRIBE_AFTER_AUTH_MS 800
#define BYD_LOCK_READ_DEFAULT_MS 6000
#define BYD_LOCK_READ_MIN_MS 1000
#define BYD_LOCK_READ_MAX_MS 15000

// ---------------------------------------------------------------------------
// Composite sequence and retry policy (milliseconds)
// ---------------------------------------------------------------------------

// Inter-step delay for composite lock sequences. Callers pass the configured
// value in byd_lock_options_t.lock_step_ms; 0 disables the extra wait.
#define BYD_LOCK_STEP_DEFAULT_MS 1000
#define BYD_LOCK_STEP_MIN_MS 0
#define BYD_LOCK_STEP_MAX_MS 3000
#define BYD_LOCK_STEP_UNIT_MS 100

// A 0x41 ("car refused") lock rejection may be retried once after the state
// has been verified and at least this long has elapsed.
#define BYD_LOCK_REJECT_CODE_41 0x41
#define BYD_LOCK_RETRY_41_MIN_MS 1000

#define BYD_RETRY_COUNT 1
#define BYD_RETRY_DELAY_MS 250
#define BYD_RETRY_MIN_BUDGET_MS 4000

// ---------------------------------------------------------------------------
// Fixed buffer and queue sizes
// ---------------------------------------------------------------------------

#define BYD_QUEUE_DEPTH 4
#define BYD_LINK_EVENT_DEPTH 8
#define BYD_NOTIFY_SLOTS 8
#define BYD_NOTIFY_SLOT_LEN 64

// ---------------------------------------------------------------------------
// Protocol sizes
// ---------------------------------------------------------------------------

#define BYD_MAC_LEN 6
#define BYD_LEGACY_UID_LEN 11
#define BYD_LEGACY_PWD_HEX_LEN 28            // ASCII hex characters shown to users
#define BYD_LEGACY_PWD_LEN 14                // decoded protocol bytes
#define BYD_DK_MAX_LEN 32
#define BYD_FRAME_LEN 20
#define BYD_LEGACY_REPLY_LEN 15
#define BYD_DK_PAYLOAD_LEN 16
#define BYD_LOCK_REPORT_LEN 15
