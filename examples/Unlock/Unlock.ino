// Unlock a BYD vehicle once with a Legacy key and print the result.
//
// Replace the placeholder MAC/UID/PWD with values loaded from your own secure
// storage. Never ship real keys in source code. The demo is for Arduino-ESP32
// 4.0.0 boards with BLE (for example ESP32-C3).

#include <Arduino.h>
#include <string.h>

#include <BydControl.h>
#include <port/BydEsp32BleLink.h>

BydEsp32BleLink bleLink;
BydControl byd(bleLink);

static void onResult(const BydResultInfo& info, void* ctx)
{
  (void)ctx;
  Serial.printf("result=%d reason=%d reject=%u verdict=%d lock=%d elapsed=%lu ms\n",
                static_cast<int>(info.result), static_cast<int>(info.reason),
                static_cast<unsigned>(info.reject_code), static_cast<int>(info.verdict),
                static_cast<int>(info.lock_state), static_cast<unsigned long>(info.elapsed_ms));
  Serial.flush();
}

static void onProgress(const BydProgress& progress, void* ctx)
{
  (void)ctx;
  Serial.printf("stage=%d elapsed=%lu ms\n", static_cast<int>(progress.stage),
                static_cast<unsigned long>(progress.elapsed_ms));
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println("BydControl Unlock example");

  BydLegacyKey key = {};
  const uint8_t mac[BYD_MAC_LEN] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  memcpy(key.mac, mac, sizeof(mac));
  key.addr_type = 0;  // 0 = public, 1 = random
  memcpy(key.uid, "00000000001", BYD_LEGACY_UID_LEN);
  memcpy(key.pwd, "0000000000000000000000000001", BYD_LEGACY_PWD_HEX_LEN);  // 28 hex chars

  if (!byd.setLegacyKey(key)) {
    Serial.println("invalid Legacy key");
    return;
  }

  BydCallbacks callbacks;
  callbacks.onResult = onResult;
  callbacks.onProgress = onProgress;
  if (!byd.begin(callbacks)) {
    Serial.println("BLE begin failed");
    return;
  }

  BydUnlockOptions options = {};  // set ac_after = true to also send AC_ON
  BydAccept accept = byd.unlock(options);
  Serial.printf("unlock accept=%d\n", static_cast<int>(accept));
}

void loop()
{
  byd.poll();
  delay(10);
}
