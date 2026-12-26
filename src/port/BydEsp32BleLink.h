#pragma once

// BydEsp32BleLink: BydLink adapter for Arduino-ESP32 4.0.0 (BLE 4.0.0
// high-level client API).
//
// BLE calls are blocking in Arduino-ESP32 4.0.0, so this adapter owns a small
// communication task that executes queued requests serially. Request methods
// only enqueue work and return immediately; results arrive through
// pollEvent()/pollNotification() from queues, so the protocol/control state
// machine keeps running on the caller's poll() context.
//
// This adapter does not parse frames, hold keys or keep any business timers.
// The library's deadlines drive protocol timeouts; the task only uses them to
// size the connect() timeout and to skip work that is already expired. Only
// one adapter instance may be active at a time because the BLE singleton
// client callbacks are owned by the active instance.
//
// Known 4.0.0 API constraints:
//  - discoverServices() and writeValue() have no timeout parameter, so the
//    task can only report their eventual status; the caller-side library
//    deadline still expires on time and moves to CLOSE.
//  - Raw GATT handles cannot address characteristics in the high-level API, so
//    this adapter always performs service/characteristic discovery and does
//    not support GATT cache hits. Use a custom BydLink with BydGattCache if
//    handle caching is required.
//
// Compile-time switches (override with build flags):
//  - BYD_CONTROL_ENABLE_ESP32_BLE=0 disables the adapter (and its BLE include)
//    for custom-link builds.
//  - BYD_ESP32_TASK_STACK (bytes), BYD_ESP32_TASK_PRIORITY, BYD_ESP32_TASK_CORE,
//    BYD_ESP32_CMD_DEPTH configure the communication task and its queue.

#include "BydLink.h"
#include "../byd_config.h"

#ifndef BYD_CONTROL_ENABLE_ESP32_BLE
#define BYD_CONTROL_ENABLE_ESP32_BLE 1
#endif

#ifndef BYD_ESP32_TASK_STACK
#define BYD_ESP32_TASK_STACK 4096
#endif

#ifndef BYD_ESP32_TASK_PRIORITY
#define BYD_ESP32_TASK_PRIORITY 1
#endif

#ifndef BYD_ESP32_TASK_CORE
#define BYD_ESP32_TASK_CORE 0
#endif

#ifndef BYD_ESP32_CMD_DEPTH
#define BYD_ESP32_CMD_DEPTH 8
#endif

#if defined(ARDUINO_ARCH_ESP32) && BYD_CONTROL_ENABLE_ESP32_BLE

#include <Arduino.h>
#include <BLE.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

class BydEsp32BleLink : public BydLink {
public:
  BydEsp32BleLink();
  ~BydEsp32BleLink() override;

  BydEsp32BleLink(const BydEsp32BleLink&) = delete;
  BydEsp32BleLink& operator=(const BydEsp32BleLink&) = delete;

  bool begin() override;
  void end() override;

  void requestConnect(const uint8_t mac[6], uint8_t addr_type, int64_t deadline_ms) override;
  void requestDiscover(const BydGattProfile& profile, int64_t deadline_ms) override;
  void requestSubscribe(uint16_t cccd_handle, int64_t deadline_ms) override;
  void requestWrite(uint16_t tx_handle, const uint8_t* data, size_t len,
                    int64_t deadline_ms) override;
  void requestDisconnect(int64_t deadline_ms) override;

  bool pollEvent(BydLinkEvent* out) override;
  bool pollNotification(uint8_t* buf, size_t cap, size_t* len) override;
  bool linkUp() const override;

private:
  enum Op : uint8_t {
    OP_CONNECT = 0,
    OP_DISCOVER,
    OP_SUBSCRIBE,
    OP_WRITE,
    OP_DISCONNECT,
    OP_STOP,
  };

  struct Command {
    Op op;
    uint8_t mac[6];
    uint8_t addr_type;
    uint16_t handle;
    uint16_t len;
    int64_t deadline_ms;
    BydGattProfile profile;
    uint8_t data[BYD_FRAME_LEN];
  };

  struct NotifyChunk {
    uint8_t len;
    uint8_t data[BYD_NOTIFY_SLOT_LEN];
  };

  static void taskEntry(void* arg);
  void taskLoop();
  void handleCommand(const Command& cmd);
  void doConnect(const Command& cmd);
  void doDiscover(const Command& cmd);
  void doSubscribe(const Command& cmd);
  void doWrite(const Command& cmd);
  void doDisconnect(const Command& cmd);

  bool enqueue(const Command& cmd);
  void postEvent(const BydLinkEvent& ev);
  void postError(int32_t status);
  void postLinkDown(int32_t status);
  void onStackDisconnect(uint8_t reason);
  void onStackNotify(const uint8_t* data, size_t len);
  void clearLinkState();

  // BLE client and discovered attribute handles (used only from the task and
  // the stack callbacks; the library never touches them).
  BLEClient client_;
  BLERemoteCharacteristic tx_char_;
  BLERemoteCharacteristic rx_char_;
  uint16_t tx_handle_;
  uint16_t rx_handle_;
  uint16_t cccd_handle_;
  volatile bool link_up_;
  bool begun_;
  bool ble_owned_;
  volatile bool task_running_;
  TaskHandle_t task_handle_;

  StaticQueue_t cmd_queue_buf_;
  alignas(8) uint8_t cmd_storage_[BYD_ESP32_CMD_DEPTH * sizeof(Command)];
  QueueHandle_t cmd_queue_;

  StaticQueue_t evt_queue_buf_;
  alignas(8) uint8_t evt_storage_[BYD_LINK_EVENT_DEPTH * sizeof(BydLinkEvent)];
  QueueHandle_t evt_queue_;

  StaticQueue_t nt_queue_buf_;
  alignas(8) uint8_t nt_storage_[BYD_NOTIFY_SLOTS * sizeof(NotifyChunk)];
  QueueHandle_t nt_queue_;

  StaticTask_t task_buf_;
  alignas(16) StackType_t task_stack_[BYD_ESP32_TASK_STACK / sizeof(StackType_t)];

  // Only one adapter can own the global BLE singleton's client callbacks.
  static BydEsp32BleLink* active_;
};

#endif  // ARDUINO_ARCH_ESP32 && BYD_CONTROL_ENABLE_ESP32_BLE
