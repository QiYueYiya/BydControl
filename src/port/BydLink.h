#pragma once

#include <stddef.h>
#include <stdint.h>

#include "byd_link_types.h"

// BydLink is the transport adapter boundary of BydControl.
//
// All request methods are called from the BydControl::poll() context, must
// return immediately and must never block on radio work. Results are delivered
// later through pollEvent()/pollNotification(). In the ESP32 adapter the
// blocking Arduino-ESP32 BLE calls live on a dedicated I/O task behind this
// interface; the protocol and control layers never see that task.

using BydGattProfile = byd_gatt_profile_t;

enum class BydLinkEventType : uint8_t {
  LinkUp,
  LinkDown,
  Discovered,
  Subscribed,
  WriteDone,
  Error,
};

struct BydLinkEvent {
  BydLinkEventType type = BydLinkEventType::Error;
  int32_t status = BYD_LINK_ERR_FAILED;
  // WriteDone only: the frame may have reached the stack even though the
  // adapter reported a timeout or an unknown outcome. The library treats such
  // a write as "possibly sent" and must not retry it automatically.
  bool may_have_sent = false;
  uint8_t conn = 0;
  uint16_t tx_handle = 0;
  uint16_t rx_handle = 0;
  uint16_t cccd_handle = 0;
  // Arrival timestamp on the adapter clock, or 0 when the adapter does not
  // provide one (the library then stamps the event when it is polled).
  int64_t at_ms = 0;
};

class BydLink {
public:
  virtual ~BydLink() {}

  // Initialize and release adapter resources (radio, task, queues).
  virtual bool begin() = 0;
  virtual void end() = 0;

  // Asynchronous requests. deadline_ms is an absolute timestamp on the same
  // clock the library uses (64-bit milliseconds); adapters may use it for
  // their own watchdog but business timeouts stay in the library.
  // mac is in display order (mac[0] is the first octet of "AA:BB:CC:DD:EE:FF");
  // addr_type is 0 for public and 1 for random.
  virtual void requestConnect(const uint8_t mac[6], uint8_t addr_type, int64_t deadline_ms) = 0;
  virtual void requestDiscover(const BydGattProfile& profile, int64_t deadline_ms) = 0;
  virtual void requestSubscribe(uint16_t cccd_handle, int64_t deadline_ms) = 0;
  virtual void requestWrite(uint16_t tx_handle, const uint8_t* data, size_t len, int64_t deadline_ms) = 0;
  virtual void requestDisconnect(int64_t deadline_ms) = 0;

  // Non-blocking event dequeue.
  virtual bool pollEvent(BydLinkEvent* out) = 0;

  // Non-blocking dequeue of one raw notification chunk. Returns false when no
  // chunk is pending or when buf is too small (the chunk stays queued).
  virtual bool pollNotification(uint8_t* buf, size_t cap, size_t* len) = 0;

  // True while the adapter considers the link established.
  virtual bool linkUp() const = 0;
};
