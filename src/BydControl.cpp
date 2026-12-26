#include "BydControl.h"

#include <string.h>

#include "port/BydLinkBridge.h"
#include "port/byd_port.h"

namespace {

// Wrapper context for BydTxGate has the exact C signature, so the function
// pointer can be passed through without a trampoline.

}  // namespace

BydControl::BydControl(BydLink& link)
    : link_(&link), gatt_cache_(nullptr), begun_(false)
{
  memset(&gatt_ops_, 0, sizeof(gatt_ops_));
  byd_link_ops_t ops = byd_link_ops_from_cpp(link_);
  byd_controller_init(&ctl_, &ops, nullptr);
}

BydControl::~BydControl()
{
  byd_controller_end(&ctl_);
  byd_zeroize(&ctl_, sizeof(ctl_));
}

bool BydControl::begin(const BydCallbacks& callbacks)
{
  if (begun_) return true;

#if defined(ARDUINO_ARCH_ESP32)
  byd_port_arduino_install();
#endif

  callbacks_ = callbacks;

  byd_callbacks_t cbs;
  memset(&cbs, 0, sizeof(cbs));
  cbs.ctx = this;
  if (callbacks_.onResult) cbs.on_result = &BydControl::cbResult;
  if (callbacks_.onLockState) cbs.on_lock_state = &BydControl::cbLockState;
  if (callbacks_.onProgress) cbs.on_progress = &BydControl::cbProgress;
  if (callbacks_.onData) cbs.on_data = &BydControl::cbData;
  if (callbacks_.onLog) cbs.on_log = &BydControl::cbLog;
  byd_controller_set_callbacks(&ctl_, &cbs);

  begun_ = byd_controller_begin(&ctl_);
  return begun_;
}

void BydControl::end()
{
  byd_controller_end(&ctl_);
  begun_ = false;
}

void BydControl::poll()
{
  if (!begun_) return;
  byd_controller_poll(&ctl_);
}

bool BydControl::setLegacyKey(const BydLegacyKey& key)
{
  return byd_controller_set_legacy_key(&ctl_, &key);
}

bool BydControl::setDkKey(const BydDkKey& key)
{
  return byd_controller_set_dk_key(&ctl_, &key);
}

void BydControl::clearKeys()
{
  byd_controller_clear_keys(&ctl_);
}

void BydControl::setPreferredFamily(BydKeyFamily family)
{
  byd_controller_set_preferred_family(&ctl_, family);
}

void BydControl::setGattCache(BydGattCache* cache)
{
  gatt_cache_ = cache;
  if (!cache) {
    memset(&gatt_ops_, 0, sizeof(gatt_ops_));
    byd_controller_set_gatt_cache(&ctl_, nullptr);
    return;
  }
  memset(&gatt_ops_, 0, sizeof(gatt_ops_));
  gatt_ops_.ctx = cache;
  gatt_ops_.load = &BydControl::gattLoad;
  gatt_ops_.store = &BydControl::gattStore;
  gatt_ops_.invalidate = &BydControl::gattInvalidate;
  byd_controller_set_gatt_cache(&ctl_, &gatt_ops_);
}

void BydControl::setTxGate(BydTxGate gate, void* ctx)
{
  byd_controller_set_tx_gate(&ctl_, gate, ctx);
}

BydAccept BydControl::unlock(const BydUnlockOptions& opt)
{
  return byd_controller_unlock(&ctl_, &opt);
}

BydAccept BydControl::lock(const BydLockOptions& opt)
{
  return byd_controller_lock(&ctl_, &opt);
}

BydAccept BydControl::acOn()
{
  return byd_controller_ac_on(&ctl_);
}

BydAccept BydControl::openTrunk()
{
  return byd_controller_open_trunk(&ctl_);
}

BydAccept BydControl::powerOff()
{
  return byd_controller_power_off(&ctl_);
}

BydAccept BydControl::closeWindows()
{
  return byd_controller_close_windows(&ctl_);
}

BydAccept BydControl::requestLockState(uint32_t timeout_ms)
{
  return byd_controller_request_lock_state(&ctl_, timeout_ms);
}

void BydControl::cancel()
{
  byd_controller_cancel(&ctl_);
}

bool BydControl::busy() const
{
  return byd_controller_busy(&ctl_);
}

BydState BydControl::state() const
{
  return byd_controller_state(&ctl_);
}

void BydControl::clearResult()
{
  byd_controller_clear_result(&ctl_);
}

bool BydControl::takeResult(BydResultInfo* out)
{
  return byd_controller_take_result(&ctl_, out);
}

bool BydControl::lastLockState(BydLockStateInfo* out)
{
  return byd_controller_last_lock_state(&ctl_, out);
}

// ---------------------------------------------------------------------------
// Callback trampolines
// ---------------------------------------------------------------------------

void BydControl::cbResult(const byd_result_info_t* info, void* ctx)
{
  BydControl* self = static_cast<BydControl*>(ctx);
  if (self && info && self->callbacks_.onResult) {
    self->callbacks_.onResult(*info, self->callbacks_.ctx);
  }
}

void BydControl::cbLockState(const byd_lock_info_t* info, void* ctx)
{
  BydControl* self = static_cast<BydControl*>(ctx);
  if (self && info && self->callbacks_.onLockState) {
    self->callbacks_.onLockState(*info, self->callbacks_.ctx);
  }
}

void BydControl::cbProgress(const byd_progress_t* progress, void* ctx)
{
  BydControl* self = static_cast<BydControl*>(ctx);
  if (self && progress && self->callbacks_.onProgress) {
    self->callbacks_.onProgress(*progress, self->callbacks_.ctx);
  }
}

void BydControl::cbData(const uint8_t* data, size_t len, void* ctx)
{
  BydControl* self = static_cast<BydControl*>(ctx);
  if (self && data && self->callbacks_.onData) {
    self->callbacks_.onData(data, len, self->callbacks_.ctx);
  }
}

void BydControl::cbLog(int level, const char* tag, const char* msg, void* ctx)
{
  BydControl* self = static_cast<BydControl*>(ctx);
  if (self && self->callbacks_.onLog) {
    self->callbacks_.onLog(level, tag, msg, self->callbacks_.ctx);
  }
}

// ---------------------------------------------------------------------------
// GATT cache trampolines
// ---------------------------------------------------------------------------

bool BydControl::gattLoad(void* ctx, const byd_gatt_key_t* key, byd_gatt_handles_t* out)
{
  BydGattCache* cache = static_cast<BydGattCache*>(ctx);
  if (!cache || !key || !out) return false;
  BydGattHandles handles;
  memset(&handles, 0, sizeof(handles));
  if (!cache->load(*key, handles)) return false;
  *out = handles;
  return true;
}

void BydControl::gattStore(void* ctx, const byd_gatt_key_t* key, const byd_gatt_handles_t* handles)
{
  BydGattCache* cache = static_cast<BydGattCache*>(ctx);
  if (cache && key && handles) cache->store(*key, *handles);
}

void BydControl::gattInvalidate(void* ctx, const byd_gatt_key_t* key)
{
  BydGattCache* cache = static_cast<BydGattCache*>(ctx);
  if (cache && key) cache->invalidate(*key);
}
