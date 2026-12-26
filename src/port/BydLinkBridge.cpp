#include "BydLinkBridge.h"

namespace {

bool bridge_begin(void* ctx)
{
  return static_cast<BydLink*>(ctx)->begin();
}

void bridge_end(void* ctx)
{
  static_cast<BydLink*>(ctx)->end();
}

void bridge_request_connect(void* ctx, const uint8_t mac[6], uint8_t addr_type, int64_t deadline_ms)
{
  static_cast<BydLink*>(ctx)->requestConnect(mac, addr_type, deadline_ms);
}

void bridge_request_discover(void* ctx, const byd_gatt_profile_t* profile, int64_t deadline_ms)
{
  static_cast<BydLink*>(ctx)->requestDiscover(*profile, deadline_ms);
}

void bridge_request_subscribe(void* ctx, uint16_t cccd_handle, int64_t deadline_ms)
{
  static_cast<BydLink*>(ctx)->requestSubscribe(cccd_handle, deadline_ms);
}

void bridge_request_write(void* ctx, uint16_t tx_handle, const uint8_t* data, size_t len, int64_t deadline_ms)
{
  static_cast<BydLink*>(ctx)->requestWrite(tx_handle, data, len, deadline_ms);
}

void bridge_request_disconnect(void* ctx, int64_t deadline_ms)
{
  static_cast<BydLink*>(ctx)->requestDisconnect(deadline_ms);
}

bool bridge_poll_event(void* ctx, byd_link_event_t* out)
{
  BydLinkEvent event;
  if (!static_cast<BydLink*>(ctx)->pollEvent(&event)) return false;
  switch (event.type) {
    case BydLinkEventType::LinkUp: out->type = BYD_LINK_EVENT_LINK_UP; break;
    case BydLinkEventType::LinkDown: out->type = BYD_LINK_EVENT_LINK_DOWN; break;
    case BydLinkEventType::Discovered: out->type = BYD_LINK_EVENT_DISCOVERED; break;
    case BydLinkEventType::Subscribed: out->type = BYD_LINK_EVENT_SUBSCRIBED; break;
    case BydLinkEventType::WriteDone: out->type = BYD_LINK_EVENT_WRITE_DONE; break;
    default: out->type = BYD_LINK_EVENT_ERROR; break;
  }
  out->status = event.status;
  out->may_have_sent = event.may_have_sent;
  out->conn = event.conn;
  out->tx_handle = event.tx_handle;
  out->rx_handle = event.rx_handle;
  out->cccd_handle = event.cccd_handle;
  out->at_ms = event.at_ms;
  return true;
}

bool bridge_poll_notification(void* ctx, uint8_t* buf, size_t cap, size_t* len)
{
  return static_cast<BydLink*>(ctx)->pollNotification(buf, cap, len);
}

bool bridge_link_up(void* ctx)
{
  return static_cast<BydLink*>(ctx)->linkUp();
}

}  // namespace

byd_link_ops_t byd_link_ops_from_cpp(BydLink* link)
{
  byd_link_ops_t ops = {};
  ops.ctx = link;
  ops.begin = &bridge_begin;
  ops.end = &bridge_end;
  ops.request_connect = &bridge_request_connect;
  ops.request_discover = &bridge_request_discover;
  ops.request_subscribe = &bridge_request_subscribe;
  ops.request_write = &bridge_request_write;
  ops.request_disconnect = &bridge_request_disconnect;
  ops.poll_event = &bridge_poll_event;
  ops.poll_notification = &bridge_poll_notification;
  ops.link_up = &bridge_link_up;
  return ops;
}
