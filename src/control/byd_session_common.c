#include "byd_session_common.h"

#include <string.h>

#include "port/byd_port.h"

void byd_reply_ring_clear(byd_reply_ring_t *ring)
{
  if (!ring) return;
  memset(ring, 0, sizeof(*ring));
}

void byd_reply_ring_push(byd_reply_ring_t *ring, const uint8_t *data, size_t len, int64_t at_ms)
{
  if (!ring || !data || !len) return;
  if (len > BYD_DK_PAYLOAD_LEN) len = BYD_DK_PAYLOAD_LEN;
  byd_reply_t *slot;
  if (ring->count >= BYD_REPLY_RING_DEPTH) {
    // Keep the newest replies: drop the oldest.
    memmove(&ring->slots[0], &ring->slots[1], sizeof(ring->slots[0]) * (BYD_REPLY_RING_DEPTH - 1));
    slot = &ring->slots[BYD_REPLY_RING_DEPTH - 1];
  } else {
    slot = &ring->slots[ring->count++];
  }
  memset(slot, 0, sizeof(*slot));
  memcpy(slot->data, data, len);
  slot->len = (uint8_t)len;
  slot->at_ms = at_ms;
}

bool byd_reply_ring_take(byd_reply_ring_t *ring, uint8_t type, int64_t earliest, int64_t latest,
                         byd_reply_t *out)
{
  if (!ring || !out) return false;
  uint8_t i = 0;
  while (i < ring->count) {
    const byd_reply_t *slot = &ring->slots[i];
    if (slot->data[0] != type) {
      ++i;
      continue;
    }
    if (slot->at_ms >= earliest && slot->at_ms <= latest) {
      *out = *slot;
      if (i + 1 < ring->count) {
        memmove(&ring->slots[i], &ring->slots[i + 1], sizeof(ring->slots[0]) * (ring->count - i - 1));
      }
      ring->count--;
      return true;
    }
    // Stale (before earliest) or late (after latest): drop it and keep looking.
    if (i + 1 < ring->count) {
      memmove(&ring->slots[i], &ring->slots[i + 1], sizeof(ring->slots[0]) * (ring->count - i - 1));
    }
    ring->count--;
  }
  return false;
}

void byd_session_drain_notifications(const byd_link_ops_t *link)
{
  if (!link || !link->poll_notification) return;
  uint8_t buf[BYD_NOTIFY_SLOT_LEN];
  size_t len = 0;
  for (unsigned i = 0; i < 32; ++i) {
    if (!link->poll_notification(link->ctx, buf, sizeof(buf), &len)) break;
  }
}

bool byd_gatt_cache_lookup(const byd_gatt_cache_ops_t *ops, const byd_gatt_key_t *key,
                           byd_gatt_handles_t *out)
{
  if (!ops || !ops->load || !key || !out) return false;
  byd_gatt_handles_t handles;
  memset(&handles, 0, sizeof(handles));
  if (!ops->load(ops->ctx, key, &handles)) return false;
  if (!handles.tx_handle || !handles.rx_handle || !handles.cccd_handle) return false;
  *out = handles;
  return true;
}

void byd_gatt_cache_save(const byd_gatt_cache_ops_t *ops, const byd_gatt_key_t *key,
                         const byd_gatt_handles_t *handles)
{
  if (!ops || !ops->store || !key || !handles) return;
  if (!handles->tx_handle || !handles->rx_handle || !handles->cccd_handle) return;
  ops->store(ops->ctx, key, handles);
}

void byd_gatt_cache_drop(const byd_gatt_cache_ops_t *ops, const byd_gatt_key_t *key)
{
  if (!ops || !ops->invalidate || !key) return;
  ops->invalidate(ops->ctx, key);
}
