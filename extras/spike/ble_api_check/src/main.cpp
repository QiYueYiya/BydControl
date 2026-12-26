// Phase 0 spike: compile-check the Arduino-ESP32 4.0.0 BLE client surface
// that BydEsp32BleLink will wrap, and keep an optional hardware probe hook.
//
// Build (no hardware needed):
//   pio run -e esp32c3
// Hardware probe (set address and enable):
//   -DBYD_SPIKE_HW_PROBE=1 -DBYD_SPIKE_TARGET_ADDR='"AA:BB:CC:DD:EE:FF"'

#include <Arduino.h>
#include <BLE.h>

#include <string.h>

#include "byd_config.h"
#include "port/BydLink.h"

#ifndef BYD_SPIKE_HW_PROBE
#define BYD_SPIKE_HW_PROBE 0
#endif

#ifndef BYD_SPIKE_TARGET_ADDR
#define BYD_SPIKE_TARGET_ADDR ""
#endif

// Canonical (big-endian) UUIDs taken from the reference firmware:
// service 42594420-4155-544f-e0a9-e50e24dcca9e,
// TX 42590002-4155-544f-e0a9-e50e24dcca9e,
// RX 42590003-4155-544f-e0a9-e50e24dcca9e.
static BydGattProfile make_profile() {
  static const uint8_t service_uuid[16] = {
      0x42, 0x59, 0x44, 0x20, 0x41, 0x55, 0x54, 0x4f,
      0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e};
  static const uint8_t tx_uuid[16] = {
      0x42, 0x59, 0x00, 0x02, 0x41, 0x55, 0x54, 0x4f,
      0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e};
  static const uint8_t rx_uuid[16] = {
      0x42, 0x59, 0x00, 0x03, 0x41, 0x55, 0x54, 0x4f,
      0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e};
  BydGattProfile profile = {};
  memcpy(profile.service_uuid, service_uuid, sizeof(service_uuid));
  profile.has_fallback = true;
  profile.fallback_service = 0x3008;
  memcpy(profile.tx_uuid, tx_uuid, sizeof(tx_uuid));
  memcpy(profile.rx_uuid, rx_uuid, sizeof(rx_uuid));
  return profile;
}

static BLEClient client;

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println("BydControl Phase 0 BLE 4.0.0 API check");
  Serial.printf("config: session=%d connect=%d discover=%d reply=%d write=%d\n",
                BYD_SESSION_MS, BYD_CONNECT_MS, BYD_DISCOVER_MS, BYD_REPLY_MS,
                BYD_HOST_WRITE_MS);
  Serial.printf("lock: verify=%d stable=%d pair=%d fresh=%d\n", BYD_LOCK_VERIFY_MS,
                BYD_LOCK_STABLE_MS, BYD_LOCK_PAIR_MS, BYD_LOCK_FRESH_MS);

  BydGattProfile profile = make_profile();
  BLEUUID service_uuid(profile.service_uuid);
  BLEUUID tx_uuid(profile.tx_uuid);
  BLEUUID rx_uuid(profile.rx_uuid);
  Serial.printf("profile: service=%s tx=%s rx=%s fallback=0x%04X\n",
                service_uuid.toString().c_str(), tx_uuid.toString().c_str(),
                rx_uuid.toString().c_str(), profile.fallback_service);

  BTStatus status = BLE.begin("byd-spike");
  Serial.printf("BLE.begin: ok=%d code=%d\n", status ? 1 : 0,
                static_cast<int>(status.code()));
  if (!status) return;

  client = BLE.createClient();
  client.onConnect([](BLEClient& c, const BLEConnInfo& conn) {
    (void)c;
    (void)conn;
    Serial.println("spike: connected");
  });
  client.onDisconnect([](BLEClient& c, const BLEConnInfo& conn, uint8_t reason) {
    (void)c;
    (void)conn;
    Serial.printf("spike: disconnected reason=0x%02X\n", reason);
  });
  client.onConnectFail([](BLEClient& c, int reason) {
    (void)c;
    Serial.printf("spike: connect failed code=%d\n", reason);
  });
  Serial.println("spike: ready (compile check only; set BYD_SPIKE_HW_PROBE=1 for radio)");

#if BYD_SPIKE_HW_PROBE
  const char* target = BYD_SPIKE_TARGET_ADDR;
  if (target[0] == '\0') {
    Serial.println("spike: BYD_SPIKE_HW_PROBE=1 requires BYD_SPIKE_TARGET_ADDR");
    return;
  }
  uint32_t t0 = millis();
  BTStatus connect_status = client.connect(BTAddress(target), BYD_CONNECT_MS);
  Serial.printf("spike: connect ok=%d code=%d elapsed=%lu ms\n", connect_status ? 1 : 0,
                static_cast<int>(connect_status.code()),
                static_cast<unsigned long>(millis() - t0));
  if (!connect_status) return;

  t0 = millis();
  BTStatus discover_status = client.discoverServices();
  Serial.printf("spike: discoverServices ok=%d code=%d elapsed=%lu ms\n",
                discover_status ? 1 : 0, static_cast<int>(discover_status.code()),
                static_cast<unsigned long>(millis() - t0));
  if (!discover_status) return;

  BLERemoteService service = client.getService(BLEUUID(profile.service_uuid));
  Serial.printf("spike: service valid=%d\n", static_cast<int>(service.getUUID().bitSize()));
  BLERemoteCharacteristic tx = service.getCharacteristic(BLEUUID(profile.tx_uuid));
  BLERemoteCharacteristic rx = service.getCharacteristic(BLEUUID(profile.rx_uuid));
  Serial.printf("spike: tx handle=%u write=%d no_rsp=%d; rx handle=%u notify=%d\n",
                tx.getHandle(), tx.canWrite() ? 1 : 0, tx.canWriteNoResponse() ? 1 : 0,
                rx.getHandle(), rx.canNotify() ? 1 : 0);
  if (rx.canNotify()) {
    BTStatus sub = rx.subscribe(BLESubscription::Notify,
                                [](BLERemoteCharacteristic& chr, const uint8_t* data,
                                   size_t len, BLESubscription mode) {
                                  (void)chr;
                                  (void)mode;
                                  Serial.printf("spike: notify len=%u\n",
                                                static_cast<unsigned>(len));
                                  (void)data;
                                });
    Serial.printf("spike: subscribe ok=%d code=%d\n", sub ? 1 : 0,
                  static_cast<int>(sub.code()));
  }
#endif
}

void loop() {
  delay(1000);
}
