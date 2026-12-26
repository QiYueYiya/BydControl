#pragma once

// C-compatible transport vocabulary shared by the control layer and the
// BydLink C++ interface. Keep this header free of C++ constructs.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Status values carried in BydLinkEvent::status.
#define BYD_LINK_OK 0
#define BYD_LINK_ERR_FAILED (-1)
#define BYD_LINK_ERR_TIMEOUT (-2)
#define BYD_LINK_ERR_NOT_CONNECTED (-3)
#define BYD_LINK_ERR_NOT_FOUND (-4)
#define BYD_LINK_ERR_BUSY (-5)
#define BYD_LINK_ERR_CANCELLED (-6)
#define BYD_LINK_ERR_BTSTACK (-7)

// GATT layout of one BYD vehicle profile.
// UUID arrays are 16 bytes in canonical big-endian order (most significant
// byte first, the same order as the UUID string form).
typedef struct {
  uint8_t service_uuid[16];
  bool has_fallback;
  uint16_t fallback_service;
  uint8_t tx_uuid[16];
  uint8_t rx_uuid[16];
} byd_gatt_profile_t;

typedef enum {
  BYD_LINK_EVENT_LINK_UP = 0,
  BYD_LINK_EVENT_LINK_DOWN,
  BYD_LINK_EVENT_DISCOVERED,
  BYD_LINK_EVENT_SUBSCRIBED,
  BYD_LINK_EVENT_WRITE_DONE,
  BYD_LINK_EVENT_ERROR,
} byd_link_event_type_t;

typedef struct {
  byd_link_event_type_t type;
  int32_t status;
  bool may_have_sent;
  uint8_t conn;
  uint16_t tx_handle;
  uint16_t rx_handle;
  uint16_t cccd_handle;
  int64_t at_ms;
} byd_link_event_t;

// Function table used by the portable control layer to drive a BydLink.
// The C++ BydLink interface is adapted onto this table by BydLinkBridge.
typedef struct {
  void *ctx;
  bool (*begin)(void *ctx);
  void (*end)(void *ctx);
  void (*request_connect)(void *ctx, const uint8_t mac[6], uint8_t addr_type, int64_t deadline_ms);
  void (*request_discover)(void *ctx, const byd_gatt_profile_t *profile, int64_t deadline_ms);
  void (*request_subscribe)(void *ctx, uint16_t cccd_handle, int64_t deadline_ms);
  void (*request_write)(void *ctx, uint16_t tx_handle, const uint8_t *data, size_t len, int64_t deadline_ms);
  void (*request_disconnect)(void *ctx, int64_t deadline_ms);
  bool (*poll_event)(void *ctx, byd_link_event_t *out);
  bool (*poll_notification)(void *ctx, uint8_t *buf, size_t cap, size_t *len);
  bool (*link_up)(void *ctx);
} byd_link_ops_t;

#ifdef __cplusplus
}
#endif
