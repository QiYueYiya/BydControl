#pragma once

// BydControl: Arduino-facing C++ facade for the BydControl library.
//
// The facade owns the portable controller, turns host-supplied callbacks into
// the C callback table and forwards the queue/configuration API. It is
// platform independent (no Arduino headers): on Arduino-ESP32 the first
// begin() installs the default time/random/PSA-crypto hooks from
// port/byd_port_arduino.cpp; native tests provide their own hooks.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "byd_types.h"
#include "control/byd_controller.h"
#include "port/BydLink.h"

// Public vocabulary (aliases of the stable C types in byd_types.h).
typedef byd_key_family_t BydKeyFamily;
typedef byd_accept_t BydAccept;
typedef byd_result_t BydResult;
typedef byd_reason_t BydReason;
typedef byd_lock_state_t BydLockState;
typedef byd_lock_verdict_t BydLockVerdict;
typedef byd_state_t BydState;
typedef byd_stage_t BydStage;
typedef byd_progress_t BydProgress;
typedef byd_result_info_t BydResultInfo;
typedef byd_lock_info_t BydLockStateInfo;
typedef byd_legacy_key_t BydLegacyKey;
typedef byd_dk_key_t BydDkKey;
typedef byd_unlock_options_t BydUnlockOptions;
typedef byd_lock_options_t BydLockOptions;
typedef byd_gatt_key_t BydGattKey;
typedef byd_gatt_handles_t BydGattHandles;

// Convenience helper: copies an exactly 28-character hexadecimal Legacy
// password into key.pwd (NUL terminated, upper or lower case). Returns false
// and leaves key.pwd untouched when the length or any character is invalid.
inline bool bydLegacyKeySetPwd(BydLegacyKey& key, const char* hex) {
  if (!hex) return false;
  size_t n = 0;
  while (n <= BYD_LEGACY_PWD_HEX_LEN && hex[n] != '\0') ++n;
  if (n != BYD_LEGACY_PWD_HEX_LEN) return false;
  for (size_t i = 0; i < BYD_LEGACY_PWD_HEX_LEN; ++i) {
    char c = hex[i];
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!ok) return false;
  }
  memcpy(key.pwd, hex, BYD_LEGACY_PWD_HEX_LEN);
  key.pwd[BYD_LEGACY_PWD_HEX_LEN] = '\0';
  return true;
}

// Host-side GATT handle cache. Storage belongs to the host; the library never
// persists handles. Note that BydEsp32BleLink (Arduino-ESP32 high-level BLE
// API) cannot operate on raw handles, so leave the cache unset with it; the
// hook is intended for custom links only.
class BydGattCache {
public:
  virtual ~BydGattCache() {}
  virtual bool load(const BydGattKey& key, BydGattHandles& out) = 0;
  virtual void store(const BydGattKey& key, const BydGattHandles& handles) = 0;
  virtual void invalidate(const BydGattKey& key) = 0;
};

// Host hook called before every control frame is built. Returning false makes
// the task finish as Cancelled with reason HookDenied.
typedef bool (*BydTxGate)(uint8_t cmd, void* ctx);

enum BydLogLevel {
  BYD_LOG_ERROR = 0,
  BYD_LOG_WARN = 1,
  BYD_LOG_INFO = 2,
  BYD_LOG_DEBUG = 3,
};

// Callbacks run inside poll(); they may call cancel() and query state, but
// must not call poll() again or block.
struct BydCallbacks {
  void* ctx = nullptr;
  void (*onResult)(const BydResultInfo& info, void* ctx) = nullptr;
  void (*onLockState)(const BydLockStateInfo& info, void* ctx) = nullptr;
  void (*onProgress)(const BydProgress& progress, void* ctx) = nullptr;
  void (*onData)(const uint8_t* data, size_t len, void* ctx) = nullptr;
  void (*onLog)(int level, const char* tag, const char* msg, void* ctx) = nullptr;
};

class BydControl {
public:
  explicit BydControl(BydLink& link);
  ~BydControl();

  BydControl(const BydControl&) = delete;
  BydControl& operator=(const BydControl&) = delete;

  // Lifecycle. begin() calls BydLink::begin(); poll() drives the state machine
  // without blocking (recommended every 5-20 ms).
  bool begin(const BydCallbacks& callbacks = BydCallbacks());
  void end();
  void poll();

  // Keys and configuration. Keys may be injected before begin(); end(),
  // clearKeys() and destruction wipe them from RAM.
  bool setLegacyKey(const BydLegacyKey& key);
  bool setDkKey(const BydDkKey& key);
  void clearKeys();
  void setPreferredFamily(BydKeyFamily family);
  void setGattCache(BydGattCache* cache);
  void setTxGate(BydTxGate gate, void* ctx = nullptr);

  // Commands (only queued; Accepted means queued, not executed).
  BydAccept unlock(const BydUnlockOptions& opt = BydUnlockOptions());
  BydAccept lock(const BydLockOptions& opt = BydLockOptions());
  BydAccept acOn();
  BydAccept openTrunk();
  BydAccept powerOff();
  BydAccept closeWindows();
  BydAccept requestLockState(uint32_t timeout_ms = BYD_LOCK_READ_DEFAULT_MS);

  // Control and status.
  void cancel();
  bool busy() const;
  BydState state() const;
  void clearResult();
  bool takeResult(BydResultInfo* out);
  bool lastLockState(BydLockStateInfo* out);

private:
  static void cbResult(const byd_result_info_t* info, void* ctx);
  static void cbLockState(const byd_lock_info_t* info, void* ctx);
  static void cbProgress(const byd_progress_t* progress, void* ctx);
  static void cbData(const uint8_t* data, size_t len, void* ctx);
  static void cbLog(int level, const char* tag, const char* msg, void* ctx);

  static bool gattLoad(void* ctx, const byd_gatt_key_t* key, byd_gatt_handles_t* out);
  static void gattStore(void* ctx, const byd_gatt_key_t* key, const byd_gatt_handles_t* handles);
  static void gattInvalidate(void* ctx, const byd_gatt_key_t* key);

  BydLink* link_;
  byd_controller_t ctl_;
  BydCallbacks callbacks_;
  BydGattCache* gatt_cache_;
  byd_gatt_cache_ops_t gatt_ops_;
  bool begun_;
};
