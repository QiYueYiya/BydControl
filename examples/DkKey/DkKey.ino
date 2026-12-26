// Unlock a BYD vehicle with a DK (new key) credential and print the result.
//
// Replace the placeholder MAC/key_slot/dk bytes with values loaded from your
// own secure storage. Never ship real keys in source code.

#include <Arduino.h>
#include <string.h>

#include <BydControl.h>
#include <port/BydEsp32BleLink.h>

BydEsp32BleLink bleLink;
BydControl byd(bleLink);

static void onResult(const BydResultInfo& info, void* ctx)
{
  (void)ctx;
  Serial.printf("dk unlock result=%d reason=%d reject=%u verdict=%d lock=%d elapsed=%lu ms\n",
                static_cast<int>(info.result), static_cast<int>(info.reason),
                static_cast<unsigned>(info.reject_code), static_cast<int>(info.verdict),
                static_cast<int>(info.lock_state), static_cast<unsigned long>(info.elapsed_ms));
  Serial.flush();
}

void setup()
{
  Serial.begin(115200);
  delay(200);
  Serial.println("BydControl DkKey example");

  BydDkKey key = {};
  const uint8_t mac[BYD_MAC_LEN] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  memcpy(key.mac, mac, sizeof(mac));
  key.addr_type = 0;
  key.key_slot = 1;
  key.dk_len = 16;
  for (uint8_t i = 0; i < key.dk_len; ++i) key.dk[i] = static_cast<uint8_t>(0x11 + i);

  if (!byd.setDkKey(key)) {
    Serial.println("invalid DK key");
    return;
  }

  BydCallbacks callbacks;
  callbacks.onResult = onResult;
  if (!byd.begin(callbacks)) {
    Serial.println("BLE begin failed");
    return;
  }

  BydAccept accept = byd.unlock();
  Serial.printf("dk unlock accept=%d\n", static_cast<int>(accept));
}

void loop()
{
  byd.poll();
  delay(10);
}
