// Read-only lock-state request: connects, authenticates and subscribes to
// lock reports without sending any control frame. The result arrives through
// onLockState/lastLockState() when two stable observations are seen or the
// timeout expires.
//
// Replace the placeholder credentials before flashing.

#include <Arduino.h>
#include <string.h>

#include <BydControl.h>
#include <port/BydEsp32BleLink.h>

BydEsp32BleLink bleLink;
BydControl byd(bleLink);

static const char* lock_state_name(BydLockState state)
{
  switch (state) {
    case BYD_LOCK_LOCKED: return "locked";
    case BYD_LOCK_UNLOCKED: return "unlocked";
    default: return "unknown";
  }
}

static void onLockState(const BydLockStateInfo& info, void* ctx)
{
  (void)ctx;
  Serial.printf("lock_state=%s valid=%d stable=%d reason=%d elapsed=%lu ms reports=%u ignored=%u\n",
                lock_state_name(info.state), info.valid ? 1 : 0, info.stable ? 1 : 0,
                static_cast<int>(info.reason), static_cast<unsigned long>(info.elapsed_ms),
                static_cast<unsigned>(info.reports), static_cast<unsigned>(info.ignored));
  Serial.flush();
}

static void onResult(const BydResultInfo& info, void* ctx)
{
  (void)ctx;
  Serial.printf("read task result=%d reason=%d elapsed=%lu ms\n", static_cast<int>(info.result),
                static_cast<int>(info.reason), static_cast<unsigned long>(info.elapsed_ms));
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println("BydControl LockStateRead example");

  BydLegacyKey key = {};
  const uint8_t mac[BYD_MAC_LEN] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  memcpy(key.mac, mac, sizeof(mac));
  key.addr_type = 0;
  memcpy(key.uid, "00000000001", BYD_LEGACY_UID_LEN);
  memcpy(key.pwd, "0000000000000000000000000001", BYD_LEGACY_PWD_HEX_LEN);  // 28 hex chars

  if (!byd.setLegacyKey(key)) {
    Serial.println("invalid Legacy key");
    return;
  }

  BydCallbacks callbacks;
  callbacks.onLockState = onLockState;
  callbacks.onResult = onResult;
  if (!byd.begin(callbacks)) {
    Serial.println("BLE begin failed");
    return;
  }

  // Timeout is clamped to 1000..15000 ms; 0 uses the 6000 ms default.
  BydAccept accept = byd.requestLockState(6000);
  Serial.printf("requestLockState accept=%d\n", static_cast<int>(accept));
}

void loop()
{
  byd.poll();
  delay(10);
}
