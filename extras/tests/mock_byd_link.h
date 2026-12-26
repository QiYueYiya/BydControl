#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <utility>
#include <vector>

#include "port/BydLink.h"

// Scriptable test double for BydLink.
//
// Phase 2 adds a virtual-clock scheduler: requests can auto-complete after a
// delay (connect/discover/subscribe/write/disconnect), and tests can hook
// writes to schedule notifications or override per-write completions.

struct MockWriteResponse {
  bool emit_done = true;
  int32_t status = BYD_LINK_OK;
  bool may_have_sent = false;
  int64_t delay_ms = 0;
};

class MockBydLink : public BydLink {
public:
  struct ConnectCall {
    uint8_t mac[6];
    uint8_t addr_type;
    int64_t deadline_ms;
  };

  struct DiscoverCall {
    BydGattProfile profile;
    int64_t deadline_ms;
  };

  struct SubscribeCall {
    uint16_t cccd_handle;
    int64_t deadline_ms;
  };

  struct WriteCall {
    uint16_t tx_handle;
    std::vector<uint8_t> data;
    int64_t deadline_ms;
  };

  bool begin() override {
    ++begin_calls;
    begun = true;
    return true;
  }

  void end() override {
    ++end_calls;
    begun = false;
    link_up = false;
    ++connect_gen;
    connecting = false;
  }

  void requestConnect(const uint8_t mac[6], uint8_t addr_type, int64_t deadline_ms) override {
    ConnectCall call = {};
    memcpy(call.mac, mac, sizeof(call.mac));
    call.addr_type = addr_type;
    call.deadline_ms = deadline_ms;
    connect_calls.push_back(call);
    if (on_connect) on_connect(*this, connect_calls.back());
    if (auto_connect) {
      uint64_t gen = ++connect_gen;
      connecting = true;
      int64_t delay = connect_delay_ms < 0 ? 0 : connect_delay_ms;
      schedule_after(delay, [this, gen]() {
        if (gen != connect_gen) return;
        connecting = false;
        BydLinkEvent event = {};
        event.type = BydLinkEventType::LinkUp;
        event.status = connect_status;
        event.conn = conn_handle;
        event.at_ms = now();
        if (connect_status == BYD_LINK_OK) link_up = true;
        events.push_back(event);
      });
    } else {
      ++connect_gen;
      connecting = true;
    }
  }

  void requestDiscover(const BydGattProfile& profile, int64_t deadline_ms) override {
    DiscoverCall call = {};
    call.profile = profile;
    call.deadline_ms = deadline_ms;
    discover_calls.push_back(call);
    if (on_discover) on_discover(*this, discover_calls.back());
    if (auto_discover) {
      int64_t delay = discover_delay_ms < 0 ? 0 : discover_delay_ms;
      int32_t status = discover_status;
      uint16_t tx = tx_handle, rx = rx_handle, cccd = cccd_handle;
      schedule_after(delay, [this, status, tx, rx, cccd]() {
        BydLinkEvent event = {};
        event.type = BydLinkEventType::Discovered;
        event.status = status;
        event.conn = conn_handle;
        event.tx_handle = tx;
        event.rx_handle = rx;
        event.cccd_handle = cccd;
        event.at_ms = now();
        events.push_back(event);
      });
    }
  }

  void requestSubscribe(uint16_t cccd_handle, int64_t deadline_ms) override {
    SubscribeCall call = {};
    call.cccd_handle = cccd_handle;
    call.deadline_ms = deadline_ms;
    subscribe_calls.push_back(call);
    if (on_subscribe) on_subscribe(*this, subscribe_calls.back());
    if (auto_subscribe) {
      int64_t delay = subscribe_delay_ms < 0 ? 0 : subscribe_delay_ms;
      int32_t status = subscribe_status;
      schedule_after(delay, [this, status]() {
        BydLinkEvent event = {};
        event.type = BydLinkEventType::Subscribed;
        event.status = status;
        event.conn = conn_handle;
        event.at_ms = now();
        events.push_back(event);
      });
    }
  }

  void requestWrite(uint16_t tx_handle, const uint8_t* data, size_t len, int64_t deadline_ms) override {
    WriteCall call = {};
    call.tx_handle = tx_handle;
    call.deadline_ms = deadline_ms;
    if (data && len) call.data.assign(data, data + len);
    const size_t index = write_calls.size();
    write_calls.push_back(call);
    if (on_write) on_write(*this, index, write_calls.back());
    MockWriteResponse response;
    auto override_it = write_responses.find(index);
    if (override_it != write_responses.end()) {
      response = override_it->second;
    } else if (write_responder) {
      response = write_responder(index, write_calls.back());
    }
    if (auto_write_done && response.emit_done) {
      int64_t delay = response.delay_ms < 0 ? 0 : response.delay_ms;
      schedule_after(delay, [this, response]() {
        BydLinkEvent event = {};
        event.type = BydLinkEventType::WriteDone;
        event.status = response.status;
        event.may_have_sent = response.may_have_sent;
        event.conn = conn_handle;
        event.at_ms = now();
        events.push_back(event);
      });
    }
  }

  void requestDisconnect(int64_t deadline_ms) override {
    ++disconnect_call_count;
    last_disconnect_deadline_ms = deadline_ms;
    if (on_disconnect) on_disconnect(*this);
    ++connect_gen;
    connecting = false;
    if (auto_disconnect) {
      int64_t delay = disconnect_delay_ms < 0 ? 0 : disconnect_delay_ms;
      schedule_after(delay, [this]() {
        link_up = false;
        BydLinkEvent event = {};
        event.type = BydLinkEventType::LinkDown;
        event.status = BYD_LINK_OK;
        event.conn = conn_handle;
        event.at_ms = now();
        events.push_back(event);
      });
    }
  }

  bool pollEvent(BydLinkEvent* out) override {
    flush();
    if (!out || events.empty()) return false;
    *out = events.front();
    events.pop_front();
    return true;
  }

  bool pollNotification(uint8_t* buf, size_t cap, size_t* len) override {
    flush();
    if (!buf || !len || notifications.empty()) return false;
    const std::vector<uint8_t>& slot = notifications.front();
    if (slot.size() > cap) return false;
    if (!slot.empty()) memcpy(buf, slot.data(), slot.size());
    *len = slot.size();
    notifications.pop_front();
    return true;
  }

  bool linkUp() const override {
    const_cast<MockBydLink*>(this)->flush();
    return link_up;
  }

  // --- Test helpers -------------------------------------------------------

  void injectEvent(const BydLinkEvent& event) {
    if (event.type == BydLinkEventType::LinkUp) link_up = true;
    if (event.type == BydLinkEventType::LinkDown) link_up = false;
    events.push_back(event);
  }

  void emitLinkUp(uint8_t conn, int64_t at_ms) {
    BydLinkEvent event = {};
    event.type = BydLinkEventType::LinkUp;
    event.status = BYD_LINK_OK;
    event.conn = conn;
    event.at_ms = at_ms;
    injectEvent(event);
  }

  void emitLinkDown(int32_t status, int64_t at_ms) {
    BydLinkEvent event = {};
    event.type = BydLinkEventType::LinkDown;
    event.status = status;
    event.at_ms = at_ms;
    injectEvent(event);
  }

  void emitDiscovered(uint8_t conn, uint16_t tx_handle, uint16_t rx_handle,
                      uint16_t cccd_handle, int64_t at_ms) {
    BydLinkEvent event = {};
    event.type = BydLinkEventType::Discovered;
    event.status = BYD_LINK_OK;
    event.conn = conn;
    event.tx_handle = tx_handle;
    event.rx_handle = rx_handle;
    event.cccd_handle = cccd_handle;
    event.at_ms = at_ms;
    injectEvent(event);
  }

  void emitSubscribed(uint8_t conn, int64_t at_ms) {
    BydLinkEvent event = {};
    event.type = BydLinkEventType::Subscribed;
    event.status = BYD_LINK_OK;
    event.conn = conn;
    event.at_ms = at_ms;
    injectEvent(event);
  }

  void emitWriteDone(int32_t status, bool may_have_sent, int64_t at_ms) {
    BydLinkEvent event = {};
    event.type = BydLinkEventType::WriteDone;
    event.status = status;
    event.may_have_sent = may_have_sent;
    event.at_ms = at_ms;
    injectEvent(event);
  }

  void emitError(int32_t status, int64_t at_ms) {
    BydLinkEvent event = {};
    event.type = BydLinkEventType::Error;
    event.status = status;
    event.at_ms = at_ms;
    injectEvent(event);
  }

  void pushNotification(const uint8_t* data, size_t len) {
    notifications.emplace_back();
    if (data && len) notifications.back().assign(data, data + len);
  }

  void clearPending() {
    events.clear();
    notifications.clear();
    scheduled.clear();
  }

  // --- Virtual-clock scripting -------------------------------------------

  int64_t now() const { return clock ? *clock : fallback_now_ms; }

  void schedule(int64_t due_ms, std::function<void()> fn) {
    scheduled.push_back(Scheduled{due_ms, next_seq++, std::move(fn)});
  }

  void schedule_after(int64_t delay_ms, std::function<void()> fn) {
    schedule(now() + (delay_ms < 0 ? 0 : delay_ms), std::move(fn));
  }

  void schedule_notification(int64_t delay_ms, const std::vector<uint8_t>& data) {
    schedule_after(delay_ms, [this, data]() { pushNotification(data.data(), data.size()); });
  }

  void schedule_event(int64_t delay_ms, const BydLinkEvent& event) {
    schedule_after(delay_ms, [this, event]() {
      BydLinkEvent copy = event;
      if (copy.at_ms == 0) copy.at_ms = now();
      injectEvent(copy);
    });
  }

  void flush() {
    if (flushing) return;
    flushing = true;
    for (unsigned guard = 0; guard < 512; ++guard) {
      size_t best = scheduled.size();
      int64_t best_due = 0;
      uint64_t best_seq = 0;
      int64_t current = now();
      for (size_t i = 0; i < scheduled.size(); ++i) {
        const Scheduled& item = scheduled[i];
        if (item.due > current) continue;
        if (best == scheduled.size() || item.due < best_due ||
            (item.due == best_due && item.seq < best_seq)) {
          best = i;
          best_due = item.due;
          best_seq = item.seq;
        }
      }
      if (best == scheduled.size()) break;
      std::function<void()> fn = std::move(scheduled[best].fn);
      scheduled.erase(scheduled.begin() + static_cast<long>(best));
      if (fn) fn();
    }
    flushing = false;
  }

  // --- Recorded calls -----------------------------------------------------

  int begin_calls = 0;
  int end_calls = 0;
  bool begun = false;
  bool link_up = false;
  int disconnect_call_count = 0;
  int64_t last_disconnect_deadline_ms = 0;
  std::vector<ConnectCall> connect_calls;
  std::vector<DiscoverCall> discover_calls;
  std::vector<SubscribeCall> subscribe_calls;
  std::vector<WriteCall> write_calls;

  // --- Scripting configuration -------------------------------------------

  int64_t* clock = nullptr;
  int64_t fallback_now_ms = 0;

  bool auto_connect = true;
  int64_t connect_delay_ms = 0;
  int32_t connect_status = BYD_LINK_OK;
  bool auto_discover = true;
  int64_t discover_delay_ms = 0;
  int32_t discover_status = BYD_LINK_OK;
  uint16_t tx_handle = 0x0012;
  uint16_t rx_handle = 0x0015;
  uint16_t cccd_handle = 0x0017;
  bool auto_subscribe = true;
  int64_t subscribe_delay_ms = 0;
  int32_t subscribe_status = BYD_LINK_OK;
  bool auto_write_done = true;
  bool auto_disconnect = true;
  int64_t disconnect_delay_ms = 0;
  uint8_t conn_handle = 1;

  std::map<size_t, MockWriteResponse> write_responses;
  std::function<MockWriteResponse(size_t index, const WriteCall& call)> write_responder;
  std::function<void(MockBydLink&, const ConnectCall&)> on_connect;
  std::function<void(MockBydLink&, const DiscoverCall&)> on_discover;
  std::function<void(MockBydLink&, const SubscribeCall&)> on_subscribe;
  std::function<void(MockBydLink&, size_t index, const WriteCall&)> on_write;
  std::function<void(MockBydLink&)> on_disconnect;

private:
  struct Scheduled {
    int64_t due;
    uint64_t seq;
    std::function<void()> fn;
  };

  std::deque<BydLinkEvent> events;
  std::deque<std::vector<uint8_t>> notifications;
  std::vector<Scheduled> scheduled;
  uint64_t next_seq = 0;
  uint64_t connect_gen = 0;
  bool connecting = false;
  bool flushing = false;
};
