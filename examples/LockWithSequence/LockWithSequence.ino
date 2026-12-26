// Lock a BYD vehicle with the full sequence:
// power off (PRE) -> 380 ms -> lock (PRIMARY) -> lock-state check -> 380 ms ->
// close windows (POST).
//
// The main result always comes from the lock step; PRE/POST results never
// replace it. Replace the placeholder credentials before flashing.

#include <Arduino.h>
#include <string.h>

#include <BydControl.h>
#include <port/BydEsp32BleLink.h>

BydEsp32BleLink bleLink;
BydControl byd(bleLink);

static void onResult(const BydResultInfo& info, void* ctx)
{
  (void)ctx;
  Serial.printf("lock result=%d reason=%d reject=%u verdict=%d lock=%d elapsed=%lu ms\n",
                static_cast<int>(info.result), static_cast<int>(info.reason),
                static_cast<unsigned>(info.reject_code), static_cast<int>(info.verdict),
                static_cast<int>(info.lock_state), static_cast<unsigned long>(info.elapsed_ms));
  Serial.flush();
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println("BydControl LockWithSequence example");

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
  callbacks.onResult = onResult;
  if (!byd.begin(callbacks)) {
    Serial.println("BLE begin failed");
    return;
  }

  BydLockOptions options = {};
  options.power_off = true;
  options.close_windows = true;
  // Optional overrides: options.power_cmd = BYD_CMD_POWER_OFF_ALT (0x09);
  // options.window_cmd = BYD_CMD_CLOSE_WINDOWS_ALT (0x0B).
  BydAccept accept = byd.lock(options);
  Serial.printf("lock accept=%d\n", static_cast<int>(accept));
}

void loop()
{
  byd.poll();
  delay(10);
}
