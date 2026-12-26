#include <unity.h>

#include <new>
#include <string.h>

#include "BydControl.h"
#include "host_crypto.h"
#include "mock_byd_link.h"
#include "port/byd_port.h"

static const int64_t kT0 = 100000;
static int64_t g_now = kT0;

static int64_t time_hook(void*) { return g_now; }

static bool random_hook(void*, uint8_t* out, size_t len) {
  for (size_t i = 0; i < len; ++i) out[i] = static_cast<uint8_t>(0x40 + i);
  return true;
}

extern "C" void setUp(void) {
  host_crypto_install();
  g_now = kT0;
  static byd_port_time_t time_ops = {nullptr, &time_hook};
  static byd_port_random_t random_ops = {nullptr, &random_hook};
  byd_port_set_time(&time_ops);
  byd_port_set_random(&random_ops);
}

extern "C" void tearDown(void) {
  byd_port_set_time(nullptr);
  byd_port_set_random(nullptr);
}

static BydLegacyKey valid_legacy_key() {
  BydLegacyKey key = {};
  const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  memcpy(key.mac, mac, sizeof(mac));
  key.addr_type = 0;
  memcpy(key.uid, "00000000001", BYD_LEGACY_UID_LEN);
  memcpy(key.pwd, "0000000000000000000000000001", BYD_LEGACY_PWD_HEX_LEN);
  return key;
}

struct Sink {
  int results = 0;
  int progress = 0;
  int lock_events = 0;
  int data_events = 0;
  BydResultInfo last = {};
  BydLockStateInfo last_lock = {};

  static void onResult(const BydResultInfo& info, void* ctx) {
    Sink* s = static_cast<Sink*>(ctx);
    s->last = info;
    s->results++;
  }
  static void onProgress(const BydProgress& progress, void* ctx) {
    (void)progress;
    static_cast<Sink*>(ctx)->progress++;
  }
  static void onLockState(const BydLockStateInfo& info, void* ctx) {
    Sink* s = static_cast<Sink*>(ctx);
    s->last_lock = info;
    s->lock_events++;
  }
  static void onData(const uint8_t*, size_t, void* ctx) {
    static_cast<Sink*>(ctx)->data_events++;
  }

  BydCallbacks callbacks() {
    BydCallbacks cb;
    cb.ctx = this;
    cb.onResult = &Sink::onResult;
    cb.onProgress = &Sink::onProgress;
    cb.onLockState = &Sink::onLockState;
    cb.onData = &Sink::onData;
    return cb;
  }
};

static void run_facade(BydControl& ctl, int64_t max_ms = 30000, int64_t step_ms = 5) {
  int64_t limit = g_now + max_ms;
  while (ctl.busy()) {
    ctl.poll();
    if (!ctl.busy()) break;
    if (g_now > limit) break;
    g_now += step_ms;
  }
  ctl.poll();
}

static void test_facade_lifecycle_queue_and_keys(void) {
  MockBydLink link;
  BydControl byd(link);

  BydLegacyKey bad = {};
  TEST_ASSERT_FALSE(byd.setLegacyKey(bad));
  BydLegacyKey key = valid_legacy_key();
  TEST_ASSERT_TRUE(byd.setLegacyKey(key));

  // Legacy password accepts 28 hex characters (14 decoded protocol bytes).
  BydLegacyKey pwd_key = valid_legacy_key();
  TEST_ASSERT_TRUE(bydLegacyKeySetPwd(pwd_key, "0123456789abcdefABCDEF012345"));
  TEST_ASSERT_EQUAL_STRING("0123456789abcdefABCDEF012345", pwd_key.pwd);
  pwd_key = valid_legacy_key();
  TEST_ASSERT_FALSE(bydLegacyKeySetPwd(pwd_key, "0123456789abcdefABCDEF01234"));
  TEST_ASSERT_FALSE(bydLegacyKeySetPwd(pwd_key, "0123456789abcdefABCDEF0123456"));
  TEST_ASSERT_FALSE(bydLegacyKeySetPwd(pwd_key, "0123456789abcdefABCDEF01234G"));
  TEST_ASSERT_FALSE(bydLegacyKeySetPwd(pwd_key, nullptr));
  TEST_ASSERT_EQUAL_STRING("0000000000000000000000000001", pwd_key.pwd);

  // Invalid password forms are rejected and leave the stored key untouched.
  BydLegacyKey bad_pwd = valid_legacy_key();
  memset(bad_pwd.pwd, '0', BYD_LEGACY_PWD_HEX_LEN);
  bad_pwd.pwd[BYD_LEGACY_PWD_HEX_LEN] = '\0';
  TEST_ASSERT_FALSE(byd.setLegacyKey(bad_pwd));
  bad_pwd = valid_legacy_key();
  memset(bad_pwd.pwd, 0, sizeof(bad_pwd.pwd));
  memcpy(bad_pwd.pwd, "0123456789abcdefABCDEF01234", 27);
  TEST_ASSERT_FALSE(byd.setLegacyKey(bad_pwd));
  bad_pwd = valid_legacy_key();
  memcpy(bad_pwd.pwd, "0123456789abcdefABCDEF01234G", BYD_LEGACY_PWD_HEX_LEN);
  TEST_ASSERT_FALSE(byd.setLegacyKey(bad_pwd));
  bad_pwd = valid_legacy_key();
  memset(bad_pwd.pwd, '1', sizeof(bad_pwd.pwd));
  TEST_ASSERT_FALSE(byd.setLegacyKey(bad_pwd));
  bad_pwd = {};
  memcpy(bad_pwd.mac, key.mac, BYD_MAC_LEN);
  memcpy(bad_pwd.uid, key.uid, BYD_LEGACY_UID_LEN);
  memcpy(bad_pwd.pwd, "00000000000001", 14);  // old raw 14-byte form is no longer accepted
  TEST_ASSERT_FALSE(byd.setLegacyKey(bad_pwd));

  // Key injected before begin() survives construction/begin.
  BydAccept accept = byd.unlock();
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(accept));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd.unlock()));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd.unlock()));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd.unlock()));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_QUEUE_FULL, static_cast<int>(byd.unlock()));
  TEST_ASSERT_TRUE(byd.busy());
  byd.cancel();
  TEST_ASSERT_FALSE(byd.busy());

  Sink sink;
  TEST_ASSERT_TRUE(byd.begin(sink.callbacks()));
  TEST_ASSERT_EQUAL_INT(1, link.begin_calls);
  TEST_ASSERT_EQUAL_INT(BYD_STATE_IDLE, static_cast<int>(byd.state()));

  // begin() with no queue does not touch the link.
  byd.poll();
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(link.connect_calls.size()));

  BydLockOptions lock_opt = {};
  lock_opt.power_off = true;
  lock_opt.power_cmd = BYD_CMD_POWER_OFF_ALT;
  lock_opt.window_cmd = 0x55;  // not a window command
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG, static_cast<int>(byd.lock(lock_opt)));

  byd.end();
  TEST_ASSERT_EQUAL_INT(1, link.end_calls);
  // end() wipes keys; commands are refused without touching the link.
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd.unlock()));
}

static void test_facade_callbacks_result_and_cancel(void) {
  MockBydLink link;
  link.auto_connect = false;
  BydControl byd(link);
  BydLegacyKey key = valid_legacy_key();
  TEST_ASSERT_TRUE(byd.setLegacyKey(key));

  Sink sink;
  TEST_ASSERT_TRUE(byd.begin(sink.callbacks()));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd.unlock()));
  run_facade(byd);

  TEST_ASSERT_FALSE(byd.busy());
  TEST_ASSERT_EQUAL_INT(1, sink.results);
  TEST_ASSERT_EQUAL_INT(1, sink.results);
  TEST_ASSERT_EQUAL_INT(BYD_RESULT_FAIL_BEFORE_TX, static_cast<int>(sink.last.result));
  TEST_ASSERT_EQUAL_INT(BYD_REASON_CONNECT_TIMEOUT, static_cast<int>(sink.last.reason));
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, sink.last.command);
  TEST_ASSERT_TRUE(sink.last.elapsed_ms >= 12000);
  TEST_ASSERT_TRUE(sink.progress > 0);
  // Legacy retry happens once: two connect attempts and two disconnect calls.
  TEST_ASSERT_EQUAL_INT(2, static_cast<int>(link.connect_calls.size()));

  // Callback delivery and takeResult are independent views of the same result.
  BydResultInfo out = {};
  TEST_ASSERT_TRUE(byd.takeResult(&out));
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, out.command);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(sink.last.result), static_cast<int>(out.result));
  TEST_ASSERT_FALSE(byd.takeResult(&out));
  byd.clearResult();
  TEST_ASSERT_FALSE(byd.takeResult(&out));

  // Cancel while waiting in the connect phase stops before any TX.
  sink.results = 0;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd.unlock()));
  byd.poll();
  g_now += 10;
  byd.cancel();
  run_facade(byd, 2000, 1);
  TEST_ASSERT_FALSE(byd.busy());
  TEST_ASSERT_EQUAL_INT(1, sink.results);
  TEST_ASSERT_EQUAL_INT(BYD_RESULT_CANCELLED, static_cast<int>(sink.last.result));
  TEST_ASSERT_EQUAL_INT(BYD_REASON_CANCELLED, static_cast<int>(sink.last.reason));
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(link.write_calls.size()));
}

struct RecordingCache : public BydGattCache {
  bool has = false;
  int loads = 0;
  int stores = 0;
  int invalidates = 0;
  BydGattHandles handles = {};
  BydKeyFamily last_family = BYD_KEY_NONE;
  uint8_t last_mac[6] = {};

  bool load(const BydGattKey& key, BydGattHandles& out) override {
    loads++;
    last_family = key.family;
    memcpy(last_mac, key.mac, sizeof(last_mac));
    if (!has) return false;
    out = handles;
    return true;
  }
  void store(const BydGattKey& key, const BydGattHandles& h) override {
    (void)key;
    stores++;
    handles = h;
    has = true;
  }
  void invalidate(const BydGattKey& key) override {
    (void)key;
    invalidates++;
    has = false;
  }
};

static void test_facade_gatt_cache_bridge(void) {
  MockBydLink link;
  BydControl byd(link);
  BydLegacyKey key = valid_legacy_key();
  TEST_ASSERT_TRUE(byd.setLegacyKey(key));

  RecordingCache cache;
  cache.has = true;
  cache.handles.tx_handle = 0x21;
  cache.handles.rx_handle = 0x23;
  cache.handles.cccd_handle = 0x25;
  byd.setGattCache(&cache);

  Sink sink;
  TEST_ASSERT_TRUE(byd.begin(sink.callbacks()));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd.unlock()));

  // Cache hit skips discovery and goes straight to subscribe.
  for (int i = 0; i < 100 && link.subscribe_calls.empty(); ++i) {
    byd.poll();
    g_now += 1;
  }
  TEST_ASSERT_EQUAL_INT(1, cache.loads);
  TEST_ASSERT_EQUAL_INT(BYD_KEY_LEGACY, static_cast<int>(cache.last_family));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(key.mac, cache.last_mac, BYD_MAC_LEN);
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(link.discover_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(link.subscribe_calls.size()));
  TEST_ASSERT_EQUAL_HEX16(0x25, link.subscribe_calls[0].cccd_handle);

  byd.cancel();
  run_facade(byd, 3000, 5);
  TEST_ASSERT_FALSE(byd.busy());

  // Clearing the cache disables the hook.
  byd.setGattCache(nullptr);
  byd.clearKeys();
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd.acOn()));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd.openTrunk()));
}

static bool object_contains(const void* obj, size_t len, const void* needle, size_t nlen) {
  const uint8_t* p = static_cast<const uint8_t*>(obj);
  const uint8_t* n = static_cast<const uint8_t*>(needle);
  if (nlen == 0 || len < nlen) return false;
  for (size_t i = 0; i + nlen <= len; ++i) {
    bool match = true;
    for (size_t j = 0; j < nlen; ++j) {
      if (p[i + j] != n[j]) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

static void test_facade_wipes_key_material(void) {
  MockBydLink link;

  BydLegacyKey legacy = {};
  const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  memcpy(legacy.mac, mac, sizeof(mac));
  legacy.addr_type = 0;
  memcpy(legacy.uid, "12345678901", BYD_LEGACY_UID_LEN);
  memcpy(legacy.pwd, "1234567890ABCDEF1234567890AB", BYD_LEGACY_PWD_HEX_LEN);

  BydDkKey dk = {};
  memcpy(dk.mac, mac, sizeof(mac));
  dk.addr_type = 1;
  dk.key_slot = 1;
  dk.dk_len = 16;
  for (int i = 0; i < 16; ++i) dk.dk[i] = static_cast<uint8_t>(0xC0 + i);

  BydControl byd(link);
  TEST_ASSERT_TRUE(byd.setLegacyKey(legacy));
  TEST_ASSERT_TRUE(byd.setDkKey(dk));
  const uint8_t* obj = reinterpret_cast<const uint8_t*>(&byd);
  TEST_ASSERT_TRUE(object_contains(obj, sizeof(BydControl), legacy.uid, BYD_LEGACY_UID_LEN));
  TEST_ASSERT_TRUE(object_contains(obj, sizeof(BydControl), legacy.pwd, BYD_LEGACY_PWD_HEX_LEN));
  TEST_ASSERT_TRUE(object_contains(obj, sizeof(BydControl), dk.dk, 16));

  // clearKeys() wipes both keys in place.
  byd.clearKeys();
  TEST_ASSERT_FALSE(object_contains(obj, sizeof(BydControl), legacy.uid, BYD_LEGACY_UID_LEN));
  TEST_ASSERT_FALSE(object_contains(obj, sizeof(BydControl), legacy.pwd, BYD_LEGACY_PWD_HEX_LEN));
  TEST_ASSERT_FALSE(object_contains(obj, sizeof(BydControl), dk.dk, 16));

  // end() wipes keys as well.
  TEST_ASSERT_TRUE(byd.setLegacyKey(legacy));
  TEST_ASSERT_TRUE(byd.setDkKey(dk));
  TEST_ASSERT_TRUE(byd.begin());
  byd.end();
  TEST_ASSERT_FALSE(object_contains(obj, sizeof(BydControl), legacy.uid, BYD_LEGACY_UID_LEN));
  TEST_ASSERT_FALSE(object_contains(obj, sizeof(BydControl), legacy.pwd, BYD_LEGACY_PWD_HEX_LEN));
  TEST_ASSERT_FALSE(object_contains(obj, sizeof(BydControl), dk.dk, 16));

  // The destructor wipes the controller even without an explicit end().
  alignas(BydControl) unsigned char storage[sizeof(BydControl)];
  BydControl* placed = new (storage) BydControl(link);
  TEST_ASSERT_TRUE(placed->setLegacyKey(legacy));
  TEST_ASSERT_TRUE(placed->setDkKey(dk));
  TEST_ASSERT_TRUE(object_contains(storage, sizeof(storage), legacy.uid, BYD_LEGACY_UID_LEN));
  TEST_ASSERT_TRUE(object_contains(storage, sizeof(storage), dk.dk, 16));
  placed->~BydControl();
  TEST_ASSERT_FALSE(object_contains(storage, sizeof(storage), legacy.uid, BYD_LEGACY_UID_LEN));
  TEST_ASSERT_FALSE(object_contains(storage, sizeof(storage), legacy.pwd, BYD_LEGACY_PWD_HEX_LEN));
  TEST_ASSERT_FALSE(object_contains(storage, sizeof(storage), dk.dk, 16));
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_facade_lifecycle_queue_and_keys);
  RUN_TEST(test_facade_callbacks_result_and_cancel);
  RUN_TEST(test_facade_gatt_cache_bridge);
  RUN_TEST(test_facade_wipes_key_material);
  return UNITY_END();
}
