#include "BydEsp32BleLink.h"

#if defined(ARDUINO_ARCH_ESP32) && BYD_CONTROL_ENABLE_ESP32_BLE

#include <string.h>

#include "byd_port.h"

namespace {

int32_t map_status(BTStatus st)
{
  switch (st.code()) {
    case BTStatus::OK: return BYD_LINK_OK;
    case BTStatus::Timeout: return BYD_LINK_ERR_TIMEOUT;
    case BTStatus::NotConnected:
    case BTStatus::NotInitialized:
    case BTStatus::InvalidState: return BYD_LINK_ERR_NOT_CONNECTED;
    case BTStatus::NotFound: return BYD_LINK_ERR_NOT_FOUND;
    case BTStatus::Busy:
    case BTStatus::AlreadyConnected: return BYD_LINK_ERR_BUSY;
    default: return BYD_LINK_ERR_FAILED;
  }
}

uint32_t remaining_timeout_ms(int64_t deadline_ms)
{
  int64_t now = byd_port_now_ms();
  int64_t rem = deadline_ms - now;
  if (rem <= 0) return 0;
  if (rem > 60000) rem = 60000;
  return static_cast<uint32_t>(rem);
}

}  // namespace

BydEsp32BleLink* BydEsp32BleLink::active_ = nullptr;

BydEsp32BleLink::BydEsp32BleLink()
    : tx_handle_(0), rx_handle_(0), cccd_handle_(0), link_up_(false), begun_(false),
      ble_owned_(false), task_running_(false), task_handle_(nullptr),
      cmd_queue_(nullptr), evt_queue_(nullptr), nt_queue_(nullptr)
{
}

BydEsp32BleLink::~BydEsp32BleLink()
{
  if (begun_ || task_running_) end();
}

bool BydEsp32BleLink::begin()
{
  if (begun_) return true;
  if (task_running_ || cmd_queue_) return false;

  byd_port_arduino_install();

  if (!BLE.isInitialized()) {
    if (!BLE.begin("BydControl")) return false;
    ble_owned_ = true;
  } else {
    ble_owned_ = false;
  }

  client_ = BLE.createClient();
  if (!client_) {
    if (ble_owned_) {
      BLE.end(false);
      ble_owned_ = false;
    }
    return false;
  }

  active_ = this;
  client_.onDisconnect([](BLEClient&, const BLEConnInfo&, uint8_t reason) {
    if (active_) active_->onStackDisconnect(reason);
  });

  cmd_queue_ = xQueueCreateStatic(BYD_ESP32_CMD_DEPTH, sizeof(Command), cmd_storage_,
                                  &cmd_queue_buf_);
  evt_queue_ = xQueueCreateStatic(BYD_LINK_EVENT_DEPTH, sizeof(BydLinkEvent), evt_storage_,
                                  &evt_queue_buf_);
  nt_queue_ = xQueueCreateStatic(BYD_NOTIFY_SLOTS, sizeof(NotifyChunk), nt_storage_,
                                 &nt_queue_buf_);
  if (!cmd_queue_ || !evt_queue_ || !nt_queue_) {
    cmd_queue_ = nullptr;
    evt_queue_ = nullptr;
    nt_queue_ = nullptr;
    active_ = nullptr;
    client_.resetCallbacks();
    client_ = BLEClient();
    if (ble_owned_) {
      BLE.end(false);
      ble_owned_ = false;
    }
    return false;
  }

  clearLinkState();
  link_up_ = false;
  task_running_ = true;
  task_handle_ = xTaskCreateStaticPinnedToCore(&BydEsp32BleLink::taskEntry, "byd_ble",
                                               sizeof(task_stack_) / sizeof(task_stack_[0]), this,
                                               BYD_ESP32_TASK_PRIORITY, task_stack_, &task_buf_,
                                               BYD_ESP32_TASK_CORE);
  if (!task_handle_) {
    task_running_ = false;
    cmd_queue_ = nullptr;
    evt_queue_ = nullptr;
    nt_queue_ = nullptr;
    active_ = nullptr;
    client_.resetCallbacks();
    client_ = BLEClient();
    if (ble_owned_) {
      BLE.end(false);
      ble_owned_ = false;
    }
    return false;
  }

  begun_ = true;
  return true;
}

void BydEsp32BleLink::end()
{
  if (cmd_queue_) xQueueReset(cmd_queue_);
  if (task_running_ && cmd_queue_) {
    Command stop;
    memset(&stop, 0, sizeof(stop));
    stop.op = OP_STOP;
    xQueueSend(cmd_queue_, &stop, pdMS_TO_TICKS(1000));
  }

  uint32_t waited = 0;
  while (task_running_ && waited < 15000) {
    vTaskDelay(pdMS_TO_TICKS(5));
    waited += 5;
  }
  if (task_running_ && task_handle_) {
    vTaskDelete(task_handle_);
    task_running_ = false;
  }
  task_handle_ = nullptr;

  if (active_ == this) active_ = nullptr;
  client_.resetCallbacks();
  if (client_.isConnected()) client_.disconnect();
  client_ = BLEClient();
  clearLinkState();
  link_up_ = false;
  cmd_queue_ = nullptr;
  evt_queue_ = nullptr;
  nt_queue_ = nullptr;

  if (ble_owned_) {
    BLE.end(false);
    ble_owned_ = false;
  }
  begun_ = false;
}

void BydEsp32BleLink::taskEntry(void* arg)
{
  static_cast<BydEsp32BleLink*>(arg)->taskLoop();
}

void BydEsp32BleLink::taskLoop()
{
  for (;;) {
    Command cmd;
    if (xQueueReceive(cmd_queue_, &cmd, portMAX_DELAY) != pdTRUE) continue;
    if (cmd.op == OP_STOP) break;
    handleCommand(cmd);
  }
  task_running_ = false;
  vTaskDelete(nullptr);
}

void BydEsp32BleLink::clearLinkState()
{
  tx_char_ = BLERemoteCharacteristic();
  rx_char_ = BLERemoteCharacteristic();
  tx_handle_ = 0;
  rx_handle_ = 0;
  cccd_handle_ = 0;
}

void BydEsp32BleLink::handleCommand(const Command& cmd)
{
  switch (cmd.op) {
    case OP_CONNECT: doConnect(cmd); break;
    case OP_DISCOVER: doDiscover(cmd); break;
    case OP_SUBSCRIBE: doSubscribe(cmd); break;
    case OP_WRITE: doWrite(cmd); break;
    case OP_DISCONNECT: doDisconnect(cmd); break;
    default: break;
  }
}

bool BydEsp32BleLink::enqueue(const Command& cmd)
{
  if (!begun_ || !cmd_queue_) return false;
  if (xQueueSend(cmd_queue_, &cmd, 0) != pdTRUE) {
    postError(BYD_LINK_ERR_BUSY);
    return false;
  }
  return true;
}

void BydEsp32BleLink::postEvent(const BydLinkEvent& ev)
{
  if (!evt_queue_) return;
  BydLinkEvent stamped = ev;
  stamped.at_ms = byd_port_now_ms();
  xQueueSend(evt_queue_, &stamped, 0);
}

void BydEsp32BleLink::postError(int32_t status)
{
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::Error;
  ev.status = status;
  postEvent(ev);
}

void BydEsp32BleLink::postLinkDown(int32_t status)
{
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::LinkDown;
  ev.status = status;
  postEvent(ev);
}

void BydEsp32BleLink::onStackDisconnect(uint8_t reason)
{
  (void)reason;
  link_up_ = false;
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::LinkDown;
  ev.status = BYD_LINK_ERR_NOT_CONNECTED;
  postEvent(ev);
}

void BydEsp32BleLink::onStackNotify(const uint8_t* data, size_t len)
{
  if (!data || len == 0 || !nt_queue_) return;
  NotifyChunk chunk;
  for (size_t off = 0; off < len; off += BYD_NOTIFY_SLOT_LEN) {
    size_t n = len - off;
    if (n > BYD_NOTIFY_SLOT_LEN) n = BYD_NOTIFY_SLOT_LEN;
    chunk.len = static_cast<uint8_t>(n);
    memcpy(chunk.data, data + off, n);
    if (xQueueSend(nt_queue_, &chunk, 0) != pdTRUE) {
      postError(BYD_LINK_ERR_FAILED);
      return;
    }
  }
}

void BydEsp32BleLink::requestConnect(const uint8_t mac[6], uint8_t addr_type, int64_t deadline_ms)
{
  if (!mac) {
    postError(BYD_LINK_ERR_FAILED);
    return;
  }
  Command cmd;
  memset(&cmd, 0, sizeof(cmd));
  cmd.op = OP_CONNECT;
  memcpy(cmd.mac, mac, sizeof(cmd.mac));
  cmd.addr_type = addr_type;
  cmd.deadline_ms = deadline_ms;
  enqueue(cmd);
}

void BydEsp32BleLink::requestDiscover(const BydGattProfile& profile, int64_t deadline_ms)
{
  Command cmd;
  memset(&cmd, 0, sizeof(cmd));
  cmd.op = OP_DISCOVER;
  memcpy(&cmd.profile, &profile, sizeof(cmd.profile));
  cmd.deadline_ms = deadline_ms;
  enqueue(cmd);
}

void BydEsp32BleLink::requestSubscribe(uint16_t cccd_handle, int64_t deadline_ms)
{
  Command cmd;
  memset(&cmd, 0, sizeof(cmd));
  cmd.op = OP_SUBSCRIBE;
  cmd.handle = cccd_handle;
  cmd.deadline_ms = deadline_ms;
  enqueue(cmd);
}

void BydEsp32BleLink::requestWrite(uint16_t tx_handle, const uint8_t* data, size_t len,
                                   int64_t deadline_ms)
{
  if (!data || len == 0 || len > BYD_FRAME_LEN) {
    postError(BYD_LINK_ERR_FAILED);
    return;
  }
  Command cmd;
  memset(&cmd, 0, sizeof(cmd));
  cmd.op = OP_WRITE;
  cmd.handle = tx_handle;
  cmd.len = static_cast<uint16_t>(len);
  memcpy(cmd.data, data, len);
  cmd.deadline_ms = deadline_ms;
  enqueue(cmd);
}

void BydEsp32BleLink::requestDisconnect(int64_t deadline_ms)
{
  Command cmd;
  memset(&cmd, 0, sizeof(cmd));
  cmd.op = OP_DISCONNECT;
  cmd.deadline_ms = deadline_ms;
  enqueue(cmd);
}

bool BydEsp32BleLink::pollEvent(BydLinkEvent* out)
{
  if (!out || !evt_queue_) return false;
  return xQueueReceive(evt_queue_, out, 0) == pdTRUE;
}

bool BydEsp32BleLink::pollNotification(uint8_t* buf, size_t cap, size_t* len)
{
  if (!buf || !len || !nt_queue_) return false;
  NotifyChunk chunk;
  if (xQueuePeek(nt_queue_, &chunk, 0) != pdTRUE) return false;
  if (chunk.len > cap) return false;
  xQueueReceive(nt_queue_, &chunk, 0);
  memcpy(buf, chunk.data, chunk.len);
  *len = chunk.len;
  return true;
}

bool BydEsp32BleLink::linkUp() const
{
  return link_up_;
}

void BydEsp32BleLink::doConnect(const Command& cmd)
{
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::LinkUp;

  uint32_t timeout = remaining_timeout_ms(cmd.deadline_ms);
  if (timeout == 0) {
    link_up_ = false;
    ev.status = BYD_LINK_ERR_TIMEOUT;
    postEvent(ev);
    return;
  }

  clearLinkState();
  uint8_t reversed[6];
  for (size_t i = 0; i < 6; ++i) reversed[i] = cmd.mac[5 - i];
  BTAddress address(reversed, cmd.addr_type ? BTAddress::Random : BTAddress::Public);

  BTStatus st = client_.connect(address, timeout);
  if (st) {
    link_up_ = true;
    ev.status = BYD_LINK_OK;
    ev.conn = static_cast<uint8_t>(client_.getHandle());
  } else {
    link_up_ = false;
    ev.status = map_status(st);
    ev.conn = 0;
  }
  postEvent(ev);
}

void BydEsp32BleLink::doDiscover(const Command& cmd)
{
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::Discovered;
  ev.conn = static_cast<uint8_t>(client_.getHandle());

  if (!client_.isConnected()) {
    ev.status = BYD_LINK_ERR_NOT_CONNECTED;
    postEvent(ev);
    return;
  }

  clearLinkState();
  BTStatus st = client_.discoverServices();
  if (!st) {
    ev.status = map_status(st);
    postEvent(ev);
    return;
  }

  BLERemoteService service = client_.getService(BLEUUID(cmd.profile.service_uuid));
  if (!service && cmd.profile.has_fallback) {
    service = client_.getService(BLEUUID(cmd.profile.fallback_service));
  }
  if (!service) {
    ev.status = BYD_LINK_ERR_NOT_FOUND;
    postEvent(ev);
    return;
  }

  BLERemoteCharacteristic tx = service.getCharacteristic(BLEUUID(cmd.profile.tx_uuid));
  BLERemoteCharacteristic rx = service.getCharacteristic(BLEUUID(cmd.profile.rx_uuid));
  if (!tx || !rx) {
    ev.status = BYD_LINK_ERR_NOT_FOUND;
    postEvent(ev);
    return;
  }
  BLERemoteDescriptor cccd = rx.getDescriptor(BLEUUID(static_cast<uint16_t>(0x2902)));
  if (!cccd) {
    ev.status = BYD_LINK_ERR_NOT_FOUND;
    postEvent(ev);
    return;
  }

  uint16_t tx_handle = tx.getHandle();
  uint16_t rx_handle = rx.getHandle();
  uint16_t cccd_handle = cccd.getHandle();
  if (tx_handle == 0 || rx_handle == 0 || cccd_handle == 0) {
    ev.status = BYD_LINK_ERR_NOT_FOUND;
    postEvent(ev);
    return;
  }

  tx_char_ = tx;
  rx_char_ = rx;
  tx_handle_ = tx_handle;
  rx_handle_ = rx_handle;
  cccd_handle_ = cccd_handle;

  ev.status = BYD_LINK_OK;
  ev.tx_handle = tx_handle;
  ev.rx_handle = rx_handle;
  ev.cccd_handle = cccd_handle;
  postEvent(ev);
}

void BydEsp32BleLink::doSubscribe(const Command& cmd)
{
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::Subscribed;
  ev.conn = static_cast<uint8_t>(client_.getHandle());

  if (!client_.isConnected()) {
    ev.status = BYD_LINK_ERR_NOT_CONNECTED;
    postEvent(ev);
    return;
  }
  if (!rx_char_ || rx_handle_ == 0 || cccd_handle_ == 0 || cmd.handle != cccd_handle_) {
    ev.status = BYD_LINK_ERR_NOT_FOUND;
    postEvent(ev);
    return;
  }

  BTStatus st = rx_char_.subscribe(BLESubscription::Notify,
                                   [](BLERemoteCharacteristic&, const uint8_t* data, size_t len,
                                      BLESubscription) {
                                     if (active_) active_->onStackNotify(data, len);
                                   });
  ev.status = st ? BYD_LINK_OK : map_status(st);
  postEvent(ev);
}

void BydEsp32BleLink::doWrite(const Command& cmd)
{
  BydLinkEvent ev = {};
  ev.type = BydLinkEventType::WriteDone;
  ev.conn = static_cast<uint8_t>(client_.getHandle());

  if (!client_.isConnected() || !tx_char_ || tx_handle_ == 0 || cmd.handle != tx_handle_) {
    ev.status = BYD_LINK_ERR_NOT_CONNECTED;
    postEvent(ev);
    return;
  }
  if (cmd.len == 0 || cmd.len > BYD_FRAME_LEN) {
    ev.status = BYD_LINK_ERR_FAILED;
    postEvent(ev);
    return;
  }

  bool no_response = tx_char_.canWriteNoResponse();
  bool with_response_supported = tx_char_.canWrite();
  if (!no_response && !with_response_supported) {
    ev.status = BYD_LINK_ERR_FAILED;
    postEvent(ev);
    return;
  }
  bool with_response = !no_response;

  BTStatus st = tx_char_.writeValue(cmd.data, cmd.len, with_response);
  if (st) {
    ev.status = BYD_LINK_OK;
  } else {
    ev.status = map_status(st);
    if (st.code() == BTStatus::Timeout) {
      ev.may_have_sent = true;
    } else if (with_response && ev.status == BYD_LINK_ERR_FAILED) {
      // A responded write failed after submission; the frame may have
      // reached the car, so the library must not treat it as safe to retry.
      ev.may_have_sent = true;
    }
  }
  postEvent(ev);
}

void BydEsp32BleLink::doDisconnect(const Command& cmd)
{
  (void)cmd;
  if (client_.isConnected()) {
    client_.disconnect();
  }
  clearLinkState();
  link_up_ = false;
  postLinkDown(BYD_LINK_OK);
}

#endif  // ARDUINO_ARCH_ESP32 && BYD_CONTROL_ENABLE_ESP32_BLE
