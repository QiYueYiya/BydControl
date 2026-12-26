#include <unity.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

#include "byd_types.h"
#include "control/byd_controller.h"
#include "port/BydLinkBridge.h"
#include "host_crypto.h"
#include "mock_byd_link.h"
#include "port/byd_port.h"
#include "protocol/byd_crc.h"
#include "protocol/byd_dk_codec.h"
#include "protocol/byd_legacy_crypto.h"
#include "protocol/byd_legacy_frames.h"

using Bytes = std::vector<uint8_t>;

// ---------------------------------------------------------------------------
// Virtual clock, deterministic random, crypto hook
// ---------------------------------------------------------------------------

static const int64_t kT0 = 100000;
static int64_t g_now = kT0;
static uint8_t g_nonce[8] = {0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
static bool g_random_ok = true;

static int64_t time_hook(void*) { return g_now; }

static bool random_hook(void*, uint8_t* out, size_t len) {
  if (!g_random_ok) return false;
  for (size_t i = 0; i < len; ++i) out[i] = g_nonce[i % sizeof(g_nonce)];
  return true;
}

extern "C" void setUp(void) {
  host_crypto_install();
  g_now = kT0;
  g_random_ok = true;
  static byd_port_time_t time_ops = {nullptr, &time_hook};
  static byd_port_random_t random_ops = {nullptr, &random_hook};
  byd_port_set_time(&time_ops);
  byd_port_set_random(&random_ops);
}

extern "C" void tearDown(void) {
  byd_port_set_time(nullptr);
  byd_port_set_random(nullptr);
}

// ---------------------------------------------------------------------------
// Controller test bench
// ---------------------------------------------------------------------------

struct Bench {
  MockBydLink link;
  byd_controller_t ctl;
  byd_result_info_t last = {};
  int results = 0;
  int progress_events = 0;
  std::vector<byd_stage_t> stages;
  std::vector<uint8_t> result_cmds;
  std::vector<byd_result_t> result_values;
  int64_t result_at = 0;
  byd_lock_info_t last_lock = {};
  int lock_events = 0;

  bool cancel_in_result = false;
  int submit_in_result_cmd = -1;
  int submissions_accepted = 0;
  bool poll_in_progress = false;

  static void on_result(const byd_result_info_t* info, void* ctx) {
    Bench* b = static_cast<Bench*>(ctx);
    b->last = *info;
    b->results++;
    b->result_at = g_now;
    b->result_cmds.push_back(info->command);
    b->result_values.push_back(info->result);
    if (b->cancel_in_result) {
      b->cancel_in_result = false;
      byd_controller_cancel(&b->ctl);
    }
    if (b->submit_in_result_cmd >= 0) {
      uint8_t cmd = static_cast<uint8_t>(b->submit_in_result_cmd);
      b->submit_in_result_cmd = -1;
      byd_request_t req = {};
      req.kind = BYD_TASK_COMMAND;
      req.cmd = cmd;
      if (byd_controller_submit(&b->ctl, &req) == BYD_ACCEPT_ACCEPTED) {
        b->submissions_accepted++;
      }
    }
  }

  static void on_progress(const byd_progress_t* progress, void* ctx) {
    Bench* b = static_cast<Bench*>(ctx);
    b->progress_events++;
    b->stages.push_back(progress->stage);
    if (b->poll_in_progress) {
      // Re-entrant poll() must be a no-op while a poll is already running.
      byd_controller_poll(&b->ctl);
    }
  }

  static void on_lock_state(const byd_lock_info_t* info, void* ctx) {
    Bench* b = static_cast<Bench*>(ctx);
    b->last_lock = *info;
    b->lock_events++;
  }

  void init() {
    memset(&ctl, 0, sizeof(ctl));
    last = {};
    results = 0;
    progress_events = 0;
    stages.clear();
    result_cmds.clear();
    result_values.clear();
    result_at = 0;
    last_lock = {};
    lock_events = 0;
    cancel_in_result = false;
    submit_in_result_cmd = -1;
    submissions_accepted = 0;
    poll_in_progress = false;

    byd_callbacks_t cb = {};
    cb.ctx = this;
    cb.on_result = &Bench::on_result;
    cb.on_progress = &Bench::on_progress;
    cb.on_lock_state = &Bench::on_lock_state;
    byd_link_ops_t ops = byd_link_ops_from_cpp(&link);
    byd_controller_init(&ctl, &ops, &cb);
    link.clock = &g_now;
    byd_controller_begin(&ctl);
  }
};

static bool run(Bench& b, int64_t limit_ms = 30000, int64_t step_ms = 1) {
  int64_t limit = g_now + limit_ms;
  for (;;) {
    byd_controller_poll(&b.ctl);
    if (!byd_controller_busy(&b.ctl)) return true;
    if (g_now > limit) return false;
    g_now += step_ms;
  }
}

static bool poll_until(Bench& b, const std::function<bool()>& pred, int64_t limit_ms = 5000) {
  int64_t limit = g_now + limit_ms;
  while (g_now <= limit) {
    byd_controller_poll(&b.ctl);
    if (pred()) return true;
    g_now += 1;
  }
  return false;
}

static void unlock_and_run(Bench& b, int64_t limit_ms = 30000, int64_t step_ms = 1) {
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_TRUE(run(b, limit_ms, step_ms));
}

static void assert_result(const Bench& b, byd_result_t result, byd_reason_t reason) {
  TEST_ASSERT_EQUAL_INT(1, b.results);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(result), static_cast<int>(b.last.result));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(reason), static_cast<int>(b.last.reason));
}

static bool has_stage(const Bench& b, byd_stage_t stage) {
  return std::find(b.stages.begin(), b.stages.end(), stage) != b.stages.end();
}

static MockWriteResponse write_resp(bool emit_done, int32_t status, bool may_have_sent, int64_t delay_ms) {
  MockWriteResponse r;
  r.emit_done = emit_done;
  r.status = status;
  r.may_have_sent = may_have_sent;
  r.delay_ms = delay_ms;
  return r;
}

// ---------------------------------------------------------------------------
// Keys and inbound frame builders
// ---------------------------------------------------------------------------

static byd_legacy_key_t legacy_key() {
  byd_legacy_key_t k = {};
  const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
  memcpy(k.mac, mac, sizeof(mac));
  k.addr_type = 1;
  memcpy(k.uid, "12345678901", BYD_LEGACY_UID_LEN);
  memcpy(k.pwd, "1234567890ABCDEF1234567890AB", BYD_LEGACY_PWD_HEX_LEN);
  return k;
}

static byd_dk_key_t dk_key() {
  byd_dk_key_t k = {};
  const uint8_t mac[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
  memcpy(k.mac, mac, sizeof(mac));
  k.addr_type = 0;
  k.key_slot = 3;
  k.dk_len = 16;
  for (size_t i = 0; i < k.dk_len; ++i) k.dk[i] = static_cast<uint8_t>(0x20 + i);
  return k;
}

static Bytes wrap_inbound(const uint8_t* payload, size_t len) {
  uint8_t f[BYD_FRAME_LEN] = {};
  f[0] = 0xb5;
  f[1] = 0x5b;
  size_t n = len < 15 ? len : 15;
  memcpy(f + 2, payload, n);
  f[17] = byd_crc8(f, 17);
  f[18] = 0xf5;
  f[19] = 0xfa;
  return Bytes(f, f + BYD_FRAME_LEN);
}

static Bytes make_legacy_version(uint8_t status) {
  uint8_t p[15] = {};
  p[0] = BYD_LEGACY_RSP_VERSION;
  p[1] = status;
  return wrap_inbound(p, sizeof(p));
}

static Bytes make_legacy_ka(uint16_t g2, uint8_t tail) {
  uint8_t p[15] = {};
  p[0] = BYD_LEGACY_RSP_KA;
  p[3] = static_cast<uint8_t>(g2 >> 8);
  p[4] = static_cast<uint8_t>(g2 & 0xff);
  p[9] = tail;
  return wrap_inbound(p, sizeof(p));
}

static Bytes make_legacy_auth(uint8_t kind, uint8_t status) {
  uint8_t p[15] = {};
  p[0] = BYD_LEGACY_RSP_AUTH;
  p[1] = kind;
  p[2] = status;
  return wrap_inbound(p, sizeof(p));
}

static Bytes make_ack(uint8_t cmd, uint8_t status) {
  uint8_t p[15] = {};
  p[0] = 0x24;
  p[1] = 0xe5;
  p[2] = cmd;
  p[3] = status;
  return wrap_inbound(p, sizeof(p));
}

static Bytes make_dk_d6(uint8_t key_state, uint8_t crc_ok) {
  uint8_t p[15] = {};
  p[0] = 0x2a;
  p[1] = 0xd6;
  p[2] = key_state;
  for (size_t i = 0; i < 8; ++i) p[3 + i] = static_cast<uint8_t>(0x11 + i);
  p[11] = crc_ok;
  return wrap_inbound(p, sizeof(p));
}

static Bytes make_dk_d8(uint8_t auth) {
  uint8_t p[15] = {};
  p[0] = 0x2b;
  p[1] = 0xd8;
  p[2] = auth;
  return wrap_inbound(p, sizeof(p));
}

static Bytes make_lock_report(uint8_t value, uint8_t b1 = 0x00) {
  uint8_t p[15] = {};
  p[0] = 0x32;
  p[1] = b1;
  p[2] = value;
  for (int i = 3; i < BYD_LOCK_REPORT_LEN; ++i) p[i] = 0x55;
  return wrap_inbound(p, sizeof(p));
}

// ---------------------------------------------------------------------------
// Reply plans driven by write index
//
// Legacy: 0 wake, 1 wake, 2 version, 3 KA, 4 UID, 5 PWD, 6 control
// DK    : 0 D5, 1 D6, 2 D8, 3 control
// ---------------------------------------------------------------------------

struct LegacyPlan {
  std::vector<uint8_t> control_cmds = {BYD_CMD_UNLOCK};
  int version_delay = 20;
  bool send_version = true;
  uint8_t version_status = 1;
  std::vector<uint8_t> task_version_status;
  int ka_delay = 20;
  bool send_ka = true;
  uint16_t g2 = 0x8001;
  uint8_t ka_tail = 0;
  bool ka_split = false;
  int e1_delay = 20;
  bool send_e1 = true;
  int e2_delay = 50;
  bool send_e2 = true;
  uint8_t e2_status = 1;
  bool send_early_e2 = false;
  int early_e2_delay = 10;
  int ack_delay = 20;
  bool send_ack = true;
  uint8_t ack_cmd_override = 0;
  uint8_t ack_status = 1;
  std::function<void(uint8_t cmd)> on_control_write;
  bool read_only = false;
  std::vector<bool> task_read_only;
  std::function<void(MockBydLink&, size_t task, uint8_t cmd)> on_lock_subscribe;
};

struct LegacyHookState {
  size_t wakes = 0;
  size_t task = 0;
  size_t local = 0;
};

static bool plan_task_read_only(bool fallback, const std::vector<bool>& flags, size_t task) {
  return task < flags.size() ? flags[task] : fallback;
}

static void install_legacy_plan(Bench& b, const LegacyPlan& plan) {
  auto p = std::make_shared<LegacyPlan>(plan);
  auto st = std::make_shared<LegacyHookState>();
  b.link.on_write = [p, st](MockBydLink& m, size_t index, const MockBydLink::WriteCall& call) {
    (void)index;
    const Bytes& d = call.data;
    // Two wake frames start each task; later frames are classified by their
    // position inside the task (version/KA/UID/PWD/control/subscribe).
    if (d.size() == 7 && d[0] == 0x5a) {
      st->wakes++;
      if (st->wakes % 2 == 1) {
        st->task++;
        st->local = 1;
      } else {
        st->local++;
      }
      return;
    }
    if (st->task == 0) return;
    size_t local = st->local++;
    size_t task = st->task - 1;
    bool ro = plan_task_read_only(p->read_only, p->task_read_only, task);
    uint8_t cmd = ro ? 0 : p->control_cmds[std::min(task, p->control_cmds.size() - 1)];
    if (local == 2) {
      if (p->send_version) {
        uint8_t status = task < p->task_version_status.size() ? p->task_version_status[task]
                                                              : p->version_status;
        m.schedule_notification(p->version_delay, make_legacy_version(status));
      }
    } else if (local == 3) {
      if (p->send_ka) {
        Bytes frame = make_legacy_ka(p->g2, p->ka_tail);
        if (p->ka_split) {
          Bytes first(frame.begin(), frame.begin() + 9);
          Bytes second(frame.begin() + 9, frame.end());
          m.schedule_notification(p->ka_delay, first);
          m.schedule_notification(p->ka_delay + 3, second);
        } else {
          m.schedule_notification(p->ka_delay, frame);
        }
      }
    } else if (local == 4) {
      if (p->send_e1) m.schedule_notification(p->e1_delay, make_legacy_auth(BYD_LEGACY_AUTH_UID, 1));
      if (p->send_early_e2) {
        m.schedule_notification(p->early_e2_delay, make_legacy_auth(BYD_LEGACY_AUTH_PWD, 1));
      }
    } else if (local == 5) {
      if (p->send_e2) m.schedule_notification(p->e2_delay, make_legacy_auth(BYD_LEGACY_AUTH_PWD, p->e2_status));
    } else if (local == 6) {
      if (ro) {
        if (p->on_lock_subscribe) p->on_lock_subscribe(m, task, cmd);
      } else {
        if (p->on_control_write) p->on_control_write(cmd);
        if (p->send_ack) {
          uint8_t ack_cmd = p->ack_cmd_override ? p->ack_cmd_override : cmd;
          m.schedule_notification(p->ack_delay, make_ack(ack_cmd, p->ack_status));
        }
      }
    } else if (local == 7) {
      if (p->on_lock_subscribe) p->on_lock_subscribe(m, task, cmd);
    }
  };
}

struct DkPlan {
  std::vector<uint8_t> control_cmds = {BYD_CMD_UNLOCK};
  int d6_delay = 20;
  bool send_d6 = true;
  uint8_t key_state = 1;
  uint8_t crc_ok = 1;
  int d8_delay = 20;
  bool send_d8 = true;
  uint8_t auth = 1;
  int ack_delay = 20;
  bool send_ack = true;
  uint8_t ack_cmd_override = 0;
  uint8_t ack_status = 1;
  std::function<void(uint8_t cmd)> on_control_write;
  bool read_only = false;
  std::vector<bool> task_read_only;
  std::function<void(MockBydLink&, size_t task, uint8_t cmd)> on_lock_subscribe;
};

struct DkHookState {
  size_t task = 0;
  size_t local = 0;
};

static void install_dk_plan(Bench& b, const DkPlan& plan) {
  auto p = std::make_shared<DkPlan>(plan);
  auto st = std::make_shared<DkHookState>();
  b.link.on_write = [p, st](MockBydLink& m, size_t index, const MockBydLink::WriteCall& call) {
    (void)index;
    const Bytes& d = call.data;
    if (d.size() == 7 && d[0] == 0x5a) {
      st->task++;
      st->local = 1;
      return;
    }
    if (st->task == 0) return;
    size_t local = st->local++;
    size_t task = st->task - 1;
    bool ro = plan_task_read_only(p->read_only, p->task_read_only, task);
    uint8_t cmd = ro ? 0 : p->control_cmds[std::min(task, p->control_cmds.size() - 1)];
    if (local == 1) {
      if (p->send_d6) m.schedule_notification(p->d6_delay, make_dk_d6(p->key_state, p->crc_ok));
    } else if (local == 2) {
      if (p->send_d8) m.schedule_notification(p->d8_delay, make_dk_d8(p->auth));
    } else if (local == 3) {
      if (ro) {
        if (p->on_lock_subscribe) p->on_lock_subscribe(m, task, cmd);
      } else {
        if (p->on_control_write) p->on_control_write(cmd);
        if (p->send_ack) {
          uint8_t ack_cmd = p->ack_cmd_override ? p->ack_cmd_override : cmd;
          m.schedule_notification(p->ack_delay, make_ack(ack_cmd, p->ack_status));
        }
      }
    } else if (local == 4) {
      if (p->on_lock_subscribe) p->on_lock_subscribe(m, task, cmd);
    }
  };
}

static void start_legacy(Bench& b, const LegacyPlan& plan) {
  b.init();
  byd_legacy_key_t key = legacy_key();
  TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &key));
  install_legacy_plan(b, plan);
}

static void start_dk(Bench& b, const DkPlan& plan) {
  b.init();
  byd_dk_key_t key = dk_key();
  TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &key));
  install_dk_plan(b, plan);
}

// Records every tx_gate check and allows all commands.
struct GateRecorder {
  std::vector<uint8_t> cmds;
  bool allow = true;
  static bool fn(uint8_t cmd, void* ctx) {
    GateRecorder* g = static_cast<GateRecorder*>(ctx);
    g->cmds.push_back(cmd);
    return g->allow;
  }
};

// Explicit per-write script for composite sequences and follow-up steps.
// Each entry maps to one write in the order the session issues them.
struct WriteScript {
  enum Kind { Wake7, Version, Ka, Uid, Pwd, Control, Subscribe, DkWake, D6, D8 };
  struct Step {
    Kind kind;
    uint8_t cmd;
    uint8_t status;
    Step(Kind k, uint8_t c = 0, uint8_t s = 1) : kind(k), cmd(c), status(s) {}
  };
  std::vector<Step> steps;
  std::vector<int64_t> at;
  int ack_delay = 20;
  std::function<void(MockBydLink&)> on_subscribe;

  void install(Bench& b) {
    WriteScript* self = this;
    b.link.on_write = [self](MockBydLink& m, size_t index, const MockBydLink::WriteCall& call) {
      (void)call;
      self->at.push_back(g_now);
      if (index >= self->steps.size()) return;
      const Step& s = self->steps[index];
      switch (s.kind) {
        case Wake7:
        case DkWake:
          break;
        case Version:
          m.schedule_notification(20, make_legacy_version(s.status));
          break;
        case Ka:
          m.schedule_notification(20, make_legacy_ka(0x8001, 0));
          break;
        case Uid:
          m.schedule_notification(20, make_legacy_auth(BYD_LEGACY_AUTH_UID, 1));
          break;
        case Pwd:
          m.schedule_notification(20, make_legacy_auth(BYD_LEGACY_AUTH_PWD, s.status));
          break;
        case Control:
          m.schedule_notification(self->ack_delay, make_ack(s.cmd, s.status));
          break;
        case Subscribe:
          if (self->on_subscribe) self->on_subscribe(m);
          break;
        case D6:
          m.schedule_notification(20, make_dk_d6(1, 1));
          break;
        case D8:
          m.schedule_notification(20, make_dk_d8(s.status));
          break;
      }
    };
  }
};

static void start_legacy_script(Bench& b, WriteScript& script) {
  b.init();
  byd_legacy_key_t key = legacy_key();
  TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &key));
  script.install(b);
}

static void start_dk_script(Bench& b, WriteScript& script) {
  b.init();
  byd_dk_key_t key = dk_key();
  TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &key));
  script.install(b);
}

// In-memory GATT handle cache implementing byd_gatt_cache_ops_t.
struct CacheStore {
  bool has = false;
  byd_gatt_key_t key = {};
  byd_gatt_handles_t handles = {};
  int loads = 0;
  int hits = 0;
  int stores = 0;
  int invalidates = 0;

  static bool load(void* ctx, const byd_gatt_key_t* k, byd_gatt_handles_t* out) {
    CacheStore* c = static_cast<CacheStore*>(ctx);
    c->loads++;
    if (!c->has) return false;
    if (memcmp(&c->key, k, sizeof(*k)) != 0) return false;
    *out = c->handles;
    c->hits++;
    return true;
  }

  static void store(void* ctx, const byd_gatt_key_t* k, const byd_gatt_handles_t* h) {
    CacheStore* c = static_cast<CacheStore*>(ctx);
    c->stores++;
    c->key = *k;
    c->handles = *h;
    c->has = true;
  }

  static void invalidate(void* ctx, const byd_gatt_key_t* k) {
    CacheStore* c = static_cast<CacheStore*>(ctx);
    c->invalidates++;
    if (c->has && memcmp(&c->key, k, sizeof(*k)) == 0) c->has = false;
  }

  byd_gatt_cache_ops_t ops() {
    byd_gatt_cache_ops_t o = {};
    o.ctx = this;
    o.load = &CacheStore::load;
    o.store = &CacheStore::store;
    o.invalidate = &CacheStore::invalidate;
    return o;
  }

  void preload(byd_key_family_t family, uint8_t addr_type, const uint8_t mac[6], uint16_t tx,
               uint16_t rx, uint16_t cccd) {
    has = true;
    memset(&key, 0, sizeof(key));
    key.family = family;
    key.addr_type = addr_type;
    memcpy(key.mac, mac, BYD_MAC_LEN);
    handles.tx_handle = tx;
    handles.rx_handle = rx;
    handles.cccd_handle = cccd;
  }
};

static void install_cache(Bench& b, CacheStore& store) {
  byd_gatt_cache_ops_t ops = store.ops();
  byd_controller_set_gatt_cache(&b.ctl, &ops);
}

struct GateState {
  int calls = 0;
  uint8_t cmd = 0;
  bool allow = false;
};

static bool gate_fn(uint8_t cmd, void* ctx) {
  GateState* g = static_cast<GateState*>(ctx);
  g->calls++;
  g->cmd = cmd;
  return g->allow;
}

// ---------------------------------------------------------------------------
// Legacy end-to-end and failure points
// ---------------------------------------------------------------------------

static void test_legacy_unlock_end_to_end(void) {
  Bench b;
  b.init();
  byd_legacy_key_t key = legacy_key();
  TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &key));
  LegacyPlan plan;
  plan.ka_split = true;
  plan.e1_delay = 20;
  plan.e2_delay = 65;
  plan.ack_delay = 25;
  install_legacy_plan(b, plan);

  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_TRUE(byd_controller_busy(&b.ctl));
  TEST_ASSERT_TRUE(run(b));
  assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
  TEST_ASSERT_EQUAL_UINT8(0, b.last.reject_code);
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNKNOWN, static_cast<int>(b.last.lock_state));
  TEST_ASSERT_FALSE(b.last.ac_attempted);
  TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
  TEST_ASSERT_FALSE(b.last.cached);
  TEST_ASSERT_FALSE(b.last.preconnected);
  TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3900);
  TEST_ASSERT_TRUE(b.last.elapsed_ms < 4800);

  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(key.mac, b.link.connect_calls[0].mac, BYD_MAC_LEN);
  TEST_ASSERT_EQUAL_UINT8(key.addr_type, b.link.connect_calls[0].addr_type);
  TEST_ASSERT_TRUE(b.link.connect_calls[0].deadline_ms > kT0);

  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
  const uint8_t svc[16] = {0x42, 0x59, 0x44, 0x20, 0x41, 0x55, 0x54, 0x4f,
                           0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, 0x9e};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(svc, b.link.discover_calls[0].profile.service_uuid, 16);
  TEST_ASSERT_TRUE(b.link.discover_calls[0].profile.has_fallback);
  TEST_ASSERT_EQUAL_HEX16(0x3008, b.link.discover_calls[0].profile.fallback_service);
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
  TEST_ASSERT_EQUAL_HEX16(b.link.cccd_handle, b.link.subscribe_calls[0].cccd_handle);

  TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls[0].data.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(byd_legacy_wake, b.link.write_calls[0].data.data(), 7);
  TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls[1].data.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(byd_legacy_wake, b.link.write_calls[1].data.data(), 7);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(byd_legacy_version, b.link.write_calls[2].data.data(), BYD_FRAME_LEN);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(byd_legacy_ka, b.link.write_calls[3].data.data(), BYD_LEGACY_KA_LEN);
  for (int i = 4; i < 7; ++i) {
    const Bytes& frame = b.link.write_calls[i].data;
    TEST_ASSERT_EQUAL_INT(BYD_FRAME_LEN, static_cast<int>(frame.size()));
    TEST_ASSERT_EQUAL_UINT8(0x5b, frame[0]);
    TEST_ASSERT_EQUAL_UINT8(0xb5, frame[1]);
    TEST_ASSERT_EQUAL_UINT8(0xf5, frame[18]);
    TEST_ASSERT_EQUAL_UINT8(0xfa, frame[19]);
    TEST_ASSERT_EQUAL_HEX16(b.link.tx_handle, b.link.write_calls[i].tx_handle);
  }

  TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
  TEST_ASSERT_FALSE(b.link.linkUp());
  TEST_ASSERT_EQUAL_INT(BYD_STAGE_DONE, static_cast<int>(b.stages.back()));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_CONNECT));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_DISCOVER));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_SUBSCRIBE));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_AUTH));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_SEND));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_WAIT_ACK));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_VERIFY));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_CLOSE));

  byd_result_info_t taken = {};
  TEST_ASSERT_TRUE(byd_controller_take_result(&b.ctl, &taken));
  TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(taken.result));
  TEST_ASSERT_FALSE(byd_controller_take_result(&b.ctl, &taken));
  TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));
  TEST_ASSERT_EQUAL_INT(BYD_STATE_IDLE, static_cast<int>(byd_controller_state(&b.ctl)));
}

static void test_legacy_version_validation(void) {
  {
    Bench b;
    LegacyPlan plan;
    plan.version_status = 0;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_VERSION_INVALID);
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
  }
  {
    Bench b;
    LegacyPlan plan;
    plan.send_version = false;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 2500);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 3600);
  }
}

static void test_legacy_ka_validation(void) {
  {
    Bench b;
    LegacyPlan plan;
    plan.g2 = 0;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_KA_INVALID);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    plan.ka_tail = 1;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_KA_INVALID);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    plan.send_ka = false;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 2600);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 3800);
  }
}

static void test_legacy_auth_outcomes(void) {
  {
    // E2 with status 0 rejects the key.
    Bench b;
    LegacyPlan plan;
    plan.e2_status = 0;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_AUTH_REJECTED, BYD_REASON_AUTH_REJECTED);
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_UINT8(0, b.last.reject_code);
  }
  {
    // E1 only, E2 never arrives: auth times out and control is never sent.
    Bench b;
    LegacyPlan plan;
    plan.send_e2 = false;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 2800);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 4000);
  }
}

static void test_legacy_early_e2_before_pwd_ignored(void) {
  {
    // An E2 reply arriving before the PWD frame was sent must not authenticate.
    Bench b;
    LegacyPlan plan;
    plan.send_e2 = false;
    plan.send_early_e2 = true;
    plan.early_e2_delay = 10;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // With a real E2 later, the session waits for it instead of accepting the early one.
    Bench b;
    LegacyPlan plan;
    plan.send_e2 = true;
    plan.e2_delay = 300;
    plan.send_early_e2 = true;
    plan.early_e2_delay = 10;
    start_legacy(b, plan);
    int64_t pwd_write_at = 0;
    int64_t control_write_at = 0;
    auto base = b.link.on_write;
    b.link.on_write = [base, &pwd_write_at, &control_write_at](
                          MockBydLink& m, size_t idx, const MockBydLink::WriteCall& call) {
      if (idx == 5) pwd_write_at = g_now;
      if (idx == 6) control_write_at = g_now;
      base(m, idx, call);
    };
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(pwd_write_at > 0);
    TEST_ASSERT_TRUE(control_write_at - pwd_write_at >= 250);
  }
}

// ---------------------------------------------------------------------------
// Legacy write and ack semantics
// ---------------------------------------------------------------------------

static void test_legacy_stale_ack_ignored(void) {
  // Ack arrives before WriteDone, so it predates sent_at and must be dropped.
  Bench b;
  LegacyPlan plan;
  plan.send_ack = false;
  start_legacy(b, plan);
  b.link.write_responses[6] = write_resp(true, BYD_LINK_OK, false, 40);
  auto base = b.link.on_write;
  b.link.on_write = [base](MockBydLink& m, size_t idx, const MockBydLink::WriteCall& call) {
    base(m, idx, call);
    if (idx == 6) m.schedule_notification(10, make_ack(BYD_CMD_UNLOCK, 1));
  };
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_ACK_TIMEOUT);
  TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
}

static void test_legacy_late_ack_after_deadline_ignored(void) {
  // Coarse polling (60 ms) makes the late ack visible in the same poll that
  // crosses the reply deadline; it is outside [sent_at, deadline] and ignored.
  Bench b;
  LegacyPlan plan;
  plan.ack_delay = 2570;
  start_legacy(b, plan);
  unlock_and_run(b, 20000, 60);
  assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_ACK_TIMEOUT);
  TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
}

static void test_legacy_wrong_cmd_ack_then_timeout(void) {
  Bench b;
  LegacyPlan plan;
  plan.ack_cmd_override = BYD_CMD_LOCK;
  start_legacy(b, plan);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_ACK_TIMEOUT);
  TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3000);
  TEST_ASSERT_TRUE(b.last.elapsed_ms < 4500);
}

static void test_legacy_ack_rejected(void) {
  Bench b;
  LegacyPlan plan;
  plan.ack_status = 5;
  start_legacy(b, plan);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_REJECTED, BYD_REASON_ACK_REJECTED);
  TEST_ASSERT_EQUAL_UINT8(5, b.last.reject_code);
  TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
}

static void test_legacy_control_write_outcomes(void) {
  {
    // No WriteDone at all: host write deadline (250 ms) means "possibly sent".
    Bench b;
    LegacyPlan plan;
    plan.send_ack = false;
    start_legacy(b, plan);
    b.link.write_responses[6] = write_resp(false, BYD_LINK_OK, false, 0);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK);
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // WriteDone timeout with may_have_sent=true: TxNoAck, never resent.
    Bench b;
    LegacyPlan plan;
    plan.send_ack = false;
    start_legacy(b, plan);
    b.link.write_responses[6] = write_resp(true, BYD_LINK_ERR_TIMEOUT, true, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK);
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // WriteDone timeout without may_have_sent: safe FailBeforeTx.
    Bench b;
    LegacyPlan plan;
    plan.send_ack = false;
    start_legacy(b, plan);
    b.link.write_responses[6] = write_resp(true, BYD_LINK_ERR_TIMEOUT, false, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_WRITE_FAILED);
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Control write reports NOT_CONNECTED before TX: safe fail -> one retry.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.write_responses[6] = write_resp(true, BYD_LINK_ERR_NOT_CONNECTED, false, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(15, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, b.link.disconnect_call_count);
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 4000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 5000);
  }
  {
    // Auth write stalled: FailBeforeTx / AuthWriteFailed within the write deadline.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.write_responses[0] = write_resp(false, BYD_LINK_OK, false, 0);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 1200);
  }
  {
    // PWD write timed out with may_have_sent=true still counts as a failed auth write.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.write_responses[5] = write_resp(true, BYD_LINK_ERR_TIMEOUT, true, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED);
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
  }
}

static void test_legacy_link_failures(void) {
  {
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.connect_status = BYD_LINK_ERR_FAILED;
    b.link.connect_delay_ms = 5;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_FAILED);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.auto_connect = false;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 12000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 13000);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.discover_status = BYD_LINK_ERR_NOT_FOUND;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_DISCOVER_FAILED);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.tx_handle = 0;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_DISCOVER_FAILED);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.subscribe_status = BYD_LINK_ERR_FAILED;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_SUBSCRIBE_FAILED);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.auto_subscribe = false;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_SUBSCRIBE_FAILED);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 5000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 6000);
  }
  {
    // Link drop while waiting for the control ack.
    Bench b;
    LegacyPlan plan;
    plan.send_ack = false;
    start_legacy(b, plan);
    auto base = b.link.on_write;
    b.link.on_write = [base](MockBydLink& m, size_t idx, const MockBydLink::WriteCall& call) {
      base(m, idx, call);
      if (idx == 6) {
        BydLinkEvent ev = {};
        ev.type = BydLinkEventType::LinkDown;
        ev.status = BYD_LINK_ERR_NOT_CONNECTED;
        ev.conn = 1;
        m.schedule_event(20, ev);
      }
    };
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK);
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Link drop while waiting for the version reply: retryable, retried once
    // and failing the same way ends with LINK_UNAVAILABLE.
    Bench b;
    LegacyPlan plan;
    plan.send_version = false;
    start_legacy(b, plan);
    auto base = b.link.on_write;
    b.link.on_write = [base](MockBydLink& m, size_t idx, const MockBydLink::WriteCall& call) {
      base(m, idx, call);
      if (call.data.size() == BYD_FRAME_LEN &&
          memcmp(call.data.data(), byd_legacy_version, BYD_FRAME_LEN) == 0) {
        BydLinkEvent ev = {};
        ev.type = BydLinkEventType::LinkDown;
        ev.status = BYD_LINK_ERR_NOT_CONNECTED;
        ev.conn = 1;
        m.schedule_event(10, ev);
      }
    };
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
  }
}

static void test_legacy_tx_gate_denied(void) {
  Bench b;
  LegacyPlan plan;
  start_legacy(b, plan);
  GateState gate;
  byd_controller_set_tx_gate(&b.ctl, &gate_fn, &gate);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_CANCELLED, BYD_REASON_HOOK_DENIED);
  TEST_ASSERT_EQUAL_INT(1, gate.calls);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, gate.cmd);
  TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
}

// ---------------------------------------------------------------------------
// DK end-to-end and failure points
// ---------------------------------------------------------------------------

static void test_dk_unlock_end_to_end(void) {
  Bench b;
  b.init();
  byd_dk_key_t key = dk_key();
  TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &key));
  DkPlan plan;
  plan.d6_delay = 30;
  plan.d8_delay = 25;
  plan.ack_delay = 30;
  install_dk_plan(b, plan);

  int64_t control_write_at = 0;
  auto base = b.link.on_write;
  b.link.on_write = [&b, base, &control_write_at](MockBydLink& m, size_t idx,
                                                  const MockBydLink::WriteCall& call) {
    if (idx == 3) control_write_at = g_now;
    base(m, idx, call);
  };

  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_TRUE(run(b));
  assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNKNOWN, static_cast<int>(b.last.lock_state));
  TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3500);
  TEST_ASSERT_TRUE(b.last.elapsed_ms < 4300);

  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(key.mac, b.link.connect_calls[0].mac, BYD_MAC_LEN);
  TEST_ASSERT_EQUAL_UINT8(key.addr_type, b.link.connect_calls[0].addr_type);

  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
  TEST_ASSERT_FALSE(b.link.discover_calls[0].profile.has_fallback);
  TEST_ASSERT_EQUAL_HEX16(0, b.link.discover_calls[0].profile.fallback_service);
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
  TEST_ASSERT_EQUAL_HEX16(b.link.cccd_handle, b.link.subscribe_calls[0].cccd_handle);

  TEST_ASSERT_EQUAL_INT(5, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(byd_dk_wake_frame, b.link.write_calls[0].data.data(), 7);
  const Bytes& d6 = b.link.write_calls[1].data;
  TEST_ASSERT_EQUAL_INT(BYD_FRAME_LEN, static_cast<int>(d6.size()));
  TEST_ASSERT_EQUAL_UINT8(0x5a, d6[0]);
  TEST_ASSERT_EQUAL_UINT8(0xa5, d6[1]);
  TEST_ASSERT_EQUAL_UINT8(0xd6, d6[2]);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(g_nonce, d6.data() + 3, 8);
  TEST_ASSERT_EQUAL_UINT8(key.key_slot, d6[11]);
  for (int i = 12; i < 17; ++i) TEST_ASSERT_EQUAL_UINT8(0xff, d6[i]);
  TEST_ASSERT_EQUAL_UINT8(byd_crc8(d6.data(), 17), d6[17]);
  TEST_ASSERT_EQUAL_UINT8(0xf5, d6[18]);
  TEST_ASSERT_EQUAL_UINT8(0xfa, d6[19]);
  for (int i = 2; i < 4; ++i) {
    const Bytes& frame = b.link.write_calls[i].data;
    TEST_ASSERT_EQUAL_INT(BYD_FRAME_LEN, static_cast<int>(frame.size()));
    TEST_ASSERT_EQUAL_UINT8(0x5b, frame[0]);
    TEST_ASSERT_EQUAL_UINT8(0xb5, frame[1]);
    TEST_ASSERT_EQUAL_UINT8(0xf5, frame[18]);
    TEST_ASSERT_EQUAL_UINT8(0xfa, frame[19]);
  }

  // Lock verification runs after the ack (3200 ms window up to the work deadline).
  TEST_ASSERT_TRUE(control_write_at > 0);
  int64_t delta = b.result_at - control_write_at;
  TEST_ASSERT_TRUE(delta >= 3150);
  TEST_ASSERT_TRUE(delta <= 3500);

  TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
  TEST_ASSERT_FALSE(b.link.linkUp());
  TEST_ASSERT_EQUAL_INT(BYD_STAGE_DONE, static_cast<int>(b.stages.back()));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_AUTH));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_SEND));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_WAIT_ACK));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_VERIFY));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_CLOSE));
}

static void test_dk_d6_failures(void) {
  {
    Bench b;
    DkPlan plan;
    plan.crc_ok = 0;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_INVALID_FRAME);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.key_state = 0;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_AUTH_REJECTED, BYD_REASON_AUTH_REJECTED);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.send_d6 = false;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 5000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 5900);
  }
}

static void test_dk_d8_failures(void) {
  {
    Bench b;
    DkPlan plan;
    plan.auth = 0;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_AUTH_REJECTED, BYD_REASON_AUTH_REJECTED);
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.send_d8 = false;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 5000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 6200);
  }
}

static void test_dk_random_unavailable(void) {
  Bench b;
  b.init();
  byd_dk_key_t key = dk_key();
  TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &key));
  DkPlan plan;
  install_dk_plan(b, plan);
  g_random_ok = false;
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_SEED_INVALID);
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
}

static void test_dk_write_and_ack_outcomes(void) {
  {
    // Control write stalled: TxNoAck, single write.
    Bench b;
    DkPlan plan;
    plan.send_ack = false;
    start_dk(b, plan);
    b.link.write_responses[3] = write_resp(false, BYD_LINK_OK, false, 0);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.send_ack = false;
    start_dk(b, plan);
    b.link.write_responses[3] = write_resp(true, BYD_LINK_ERR_TIMEOUT, true, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.send_ack = false;
    start_dk(b, plan);
    b.link.write_responses[3] = write_resp(true, BYD_LINK_ERR_NOT_CONNECTED, false, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // D6 stalled: auth write failure, no D8 or control sent.
    Bench b;
    DkPlan plan;
    start_dk(b, plan);
    b.link.write_responses[1] = write_resp(false, BYD_LINK_OK, false, 0);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 1200);
  }
  {
    Bench b;
    DkPlan plan;
    start_dk(b, plan);
    b.link.write_responses[1] = write_resp(true, BYD_LINK_ERR_TIMEOUT, true, 10);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_AUTH_WRITE_FAILED);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.ack_status = 3;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_REJECTED, BYD_REASON_ACK_REJECTED);
    TEST_ASSERT_EQUAL_UINT8(3, b.last.reject_code);
    TEST_ASSERT_EQUAL_INT(5, static_cast<int>(b.link.write_calls.size()));
  }
  {
    Bench b;
    DkPlan plan;
    plan.send_ack = false;
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_ACK_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 4200);
  }
}

static void test_dk_tx_gate_denied(void) {
  Bench b;
  DkPlan plan;
  start_dk(b, plan);
  GateState gate;
  byd_controller_set_tx_gate(&b.ctl, &gate_fn, &gate);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_CANCELLED, BYD_REASON_HOOK_DENIED);
  TEST_ASSERT_EQUAL_INT(1, gate.calls);
  TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.link.write_calls.size()));
}

// ---------------------------------------------------------------------------
// Controller configuration, queue, cancellation, callbacks
// ---------------------------------------------------------------------------

static void test_key_validation_and_accept_rules(void) {
  Bench b;
  b.init();
  byd_legacy_key_t lk = legacy_key();
  byd_dk_key_t dk = dk_key();

  // Argument validation happens before key lookup.
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG,
                        static_cast<int>(byd_controller_submit(&b.ctl, nullptr)));
  byd_request_t req = {};
  req.kind = BYD_TASK_COMMAND;
  req.cmd = 0x04;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG, static_cast<int>(byd_controller_submit(&b.ctl, &req)));
  req.cmd = BYD_CMD_UNLOCK;
  req.kind = BYD_TASK_LOCK_READ;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG, static_cast<int>(byd_controller_submit(&b.ctl, &req)));
  req.kind = BYD_TASK_COMMAND;
  req.cmd = BYD_CMD_LOCK;
  req.lock.power_cmd = BYD_CMD_UNLOCK;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG, static_cast<int>(byd_controller_submit(&b.ctl, &req)));
  req.lock.power_cmd = 0;
  req.lock.window_cmd = BYD_CMD_LOCK;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG, static_cast<int>(byd_controller_submit(&b.ctl, &req)));
  // Valid request but no key configured.
  req.lock.window_cmd = 0;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_submit(&b.ctl, &req)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED,
                        static_cast<int>(byd_controller_request_lock_state(&b.ctl, 0)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG,
                        static_cast<int>(byd_controller_request_lock_state(nullptr, 0)));

  // Legacy key validation.
  TEST_ASSERT_FALSE(byd_controller_set_legacy_key(nullptr, &lk));
  TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, nullptr));
  {
    byd_legacy_key_t bad = legacy_key();
    memset(bad.mac, 0, BYD_MAC_LEN);
    TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, &bad));
    bad = legacy_key();
    memset(bad.mac, 0xff, BYD_MAC_LEN);
    TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, &bad));
    bad = legacy_key();
    bad.addr_type = 2;
    TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, &bad));
    bad = legacy_key();
    bad.uid[3] = 'A';
    TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, &bad));
    bad = legacy_key();
    memset(bad.uid, 0, BYD_LEGACY_UID_LEN);
    TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, &bad));
    bad = legacy_key();
    memset(bad.pwd, 0, sizeof(bad.pwd));
    TEST_ASSERT_FALSE(byd_controller_set_legacy_key(&b.ctl, &bad));
  }
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &lk));

  // DK key validation.
  TEST_ASSERT_FALSE(byd_controller_set_dk_key(nullptr, &dk));
  TEST_ASSERT_FALSE(byd_controller_set_dk_key(&b.ctl, nullptr));
  {
    byd_dk_key_t bad = dk_key();
    bad.dk_len = 0;
    TEST_ASSERT_FALSE(byd_controller_set_dk_key(&b.ctl, &bad));
    bad = dk_key();
    bad.dk_len = BYD_DK_MAX_LEN + 1;
    TEST_ASSERT_FALSE(byd_controller_set_dk_key(&b.ctl, &bad));
    bad = dk_key();
    memset(bad.dk, 0, sizeof(bad.dk));
    TEST_ASSERT_FALSE(byd_controller_set_dk_key(&b.ctl, &bad));
    bad = dk_key();
    bad.addr_type = 2;
    TEST_ASSERT_FALSE(byd_controller_set_dk_key(&b.ctl, &bad));
    bad = dk_key();
    memset(bad.mac, 0, BYD_MAC_LEN);
    TEST_ASSERT_FALSE(byd_controller_set_dk_key(&b.ctl, &bad));
  }
  TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &dk));

  // Queue depth 4.
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                        static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_ac_on(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_power_off(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_QUEUE_FULL, static_cast<int>(byd_controller_close_windows(&b.ctl)));
  TEST_ASSERT_TRUE(byd_controller_busy(&b.ctl));
  byd_controller_cancel(&b.ctl);
  TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));

  byd_lock_options_t lopt = {};
  lopt.power_off = true;
  lopt.power_cmd = BYD_CMD_POWER_OFF_ALT;
  lopt.close_windows = true;
  lopt.window_cmd = BYD_CMD_CLOSE_WINDOWS_ALT;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &lopt)));
  byd_controller_cancel(&b.ctl);

  // Clearing keys blocks new requests.
  byd_controller_clear_keys(&b.ctl);
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_ac_on(&b.ctl)));

  // end() closes the link and wipes key configuration.
  TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &dk));
  byd_controller_end(&b.ctl);
  TEST_ASSERT_EQUAL_INT(1, b.link.end_calls);
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_ac_on(&b.ctl)));
}

static void inspect_selected_family(Bench& b, bool expect_dk) {
  TEST_ASSERT_TRUE(poll_until(b, [&b]() { return !b.link.discover_calls.empty(); }, 3000));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
  TEST_ASSERT_EQUAL_INT(expect_dk ? 0 : 1, b.link.discover_calls[0].profile.has_fallback ? 1 : 0);
  if (!expect_dk) {
    TEST_ASSERT_EQUAL_HEX16(0x3008, b.link.discover_calls[0].profile.fallback_service);
  }
  byd_controller_cancel(&b.ctl);
}

static void test_family_selection_and_preference(void) {
  byd_legacy_key_t lk = legacy_key();
  byd_dk_key_t dk = dk_key();
  {
    // Both configured, no preference: DK wins.
    Bench b;
    b.init();
    TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &lk));
    TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &dk));
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    inspect_selected_family(b, true);
  }
  {
    // Explicit Legacy preference.
    Bench b;
    b.init();
    TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &lk));
    TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &dk));
    byd_controller_set_preferred_family(&b.ctl, BYD_KEY_LEGACY);
    // Invalid preference value is ignored.
    byd_controller_set_preferred_family(&b.ctl, static_cast<byd_key_family_t>(99));
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    inspect_selected_family(b, false);
  }
  {
    // Legacy only, no preference: Legacy.
    Bench b;
    b.init();
    TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &lk));
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    inspect_selected_family(b, false);
  }
  {
    // Preferred DK is not configured: reject without touching the link.
    Bench b;
    b.init();
    TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &lk));
    byd_controller_set_preferred_family(&b.ctl, BYD_KEY_DK);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.connect_calls.size()));
  }
  {
    // Preferred Legacy is not configured: reject without touching the link.
    Bench b;
    b.init();
    TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &dk));
    byd_controller_set_preferred_family(&b.ctl, BYD_KEY_LEGACY);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_NOT_CONFIGURED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.connect_calls.size()));
  }
}

static void test_queue_full_and_cancel_before_start(void) {
  Bench b;
  LegacyPlan plan;
  start_legacy(b, plan);

  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_ac_on(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_power_off(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_close_windows(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_QUEUE_FULL, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_TRUE(byd_controller_busy(&b.ctl));

  // One poll starts the first task; the queue still accepts up to its depth.
  byd_controller_poll(&b.ctl);
  TEST_ASSERT_TRUE(byd_controller_busy(&b.ctl));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_ac_on(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_QUEUE_FULL, static_cast<int>(byd_controller_close_windows(&b.ctl)));

  // Cancel drops the queued requests and stops the current task before any write.
  byd_controller_cancel(&b.ctl);
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_CONNECT));
  TEST_ASSERT_TRUE(run(b));
  assert_result(b, BYD_RESULT_CANCELLED, BYD_REASON_CANCELLED);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
  TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));
}

static void test_cancel_during_auth_stops_before_control(void) {
  Bench b;
  LegacyPlan plan;
  plan.send_version = false;
  start_legacy(b, plan);
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_TRUE(poll_until(b, [&b]() { return b.link.write_calls.size() >= 3; }, 3000));
  byd_controller_cancel(&b.ctl);
  int64_t writes_at_cancel = static_cast<int64_t>(b.link.write_calls.size());
  TEST_ASSERT_TRUE(run(b));
  assert_result(b, BYD_RESULT_CANCELLED, BYD_REASON_CANCELLED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(writes_at_cancel), static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, b.link.disconnect_call_count);
}

static void test_cancel_after_tx_ignored(void) {
  Bench b;
  LegacyPlan plan;
  plan.on_control_write = [&b](uint8_t) { byd_controller_cancel(&b.ctl); };
  start_legacy(b, plan);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
  TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_FALSE(b.ctl.cancel_requested);
}

static void test_sequential_queue_order(void) {
  Bench b;
  LegacyPlan plan;
  plan.control_cmds = {BYD_CMD_UNLOCK, BYD_CMD_AC_ON, BYD_CMD_CLOSE_WINDOWS};
  start_legacy(b, plan);

  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_ac_on(&b.ctl)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_close_windows(&b.ctl)));
  TEST_ASSERT_TRUE(run(b, 12000));

  TEST_ASSERT_EQUAL_INT(3, b.results);
  TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.result_cmds.size()));
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.result_cmds[0]);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_AC_ON, b.result_cmds[1]);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_CLOSE_WINDOWS, b.result_cmds[2]);
  for (int i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.result_values[i]));
  }
  TEST_ASSERT_EQUAL_INT(22, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(3, static_cast<int>(b.link.discover_calls.size()));
  TEST_ASSERT_EQUAL_INT(3, b.link.disconnect_call_count);
}

static void test_callbacks_cancel_and_resubmit(void) {
  {
    // Submitting from on_result is accepted and runs as the next task.
    Bench b;
    LegacyPlan plan;
    plan.control_cmds = {BYD_CMD_UNLOCK, BYD_CMD_AC_ON};
    start_legacy(b, plan);
    b.submit_in_result_cmd = BYD_CMD_AC_ON;
    unlock_and_run(b);
    TEST_ASSERT_EQUAL_INT(2, b.results);
    TEST_ASSERT_EQUAL_INT(1, b.submissions_accepted);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.result_cmds.size()));
    TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.result_cmds[0]);
    TEST_ASSERT_EQUAL_UINT8(BYD_CMD_AC_ON, b.result_cmds[1]);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.result_values[0]));
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.result_values[1]));
    TEST_ASSERT_EQUAL_INT(15, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Cancelling from on_result drops requests that are still queued.
    Bench b;
    LegacyPlan plan;
    plan.control_cmds = {BYD_CMD_UNLOCK, BYD_CMD_AC_ON};
    start_legacy(b, plan);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_ac_on(&b.ctl)));
    b.cancel_in_result = true;
    TEST_ASSERT_TRUE(run(b));
    TEST_ASSERT_EQUAL_INT(1, b.results);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.result));
    TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));
  }
}

static void test_poll_reentrancy_guard(void) {
  Bench b;
  LegacyPlan plan;
  start_legacy(b, plan);
  b.poll_in_progress = true;
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
  TEST_ASSERT_TRUE(b.progress_events > 0);
  TEST_ASSERT_FALSE(b.ctl.in_poll);
  TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
}

static void test_cleared_keys_path_does_not_touch_link(void) {
  Bench b;
  LegacyPlan plan;
  start_legacy(b, plan);
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  byd_controller_clear_keys(&b.ctl);
  TEST_ASSERT_TRUE(run(b));
  assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_NOT_CONFIGURED);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
  TEST_ASSERT_EQUAL_UINT32(0, b.last.elapsed_ms);
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(0, b.link.disconnect_call_count);
  TEST_ASSERT_EQUAL_INT(BYD_STAGE_DONE, static_cast<int>(b.stages.back()));
  TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));
}

// ---------------------------------------------------------------------------
// Lock state verification and read-only requests
// ---------------------------------------------------------------------------

static void test_legacy_lock_verify_confirmed(void) {
  Bench b;
  LegacyPlan plan;
  plan.ack_delay = 25;
  int64_t control_at = 0;
  int64_t subscribe_at = 0;
  plan.on_control_write = [&control_at](uint8_t) { control_at = g_now; };
  plan.on_lock_subscribe = [&subscribe_at](MockBydLink& m, size_t, uint8_t) {
    subscribe_at = g_now;
    m.schedule_notification(50, make_lock_report(0x0f));
    m.schedule_notification(170, make_lock_report(0x0f));
  };
  start_legacy(b, plan);
  unlock_and_run(b);

  assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last.lock_state));
  TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_VERIFY));

  // Subscribe waits for the 800 ms post-auth gate and the 65 ms ack delay.
  TEST_ASSERT_TRUE(control_at > 0 && subscribe_at > 0);
  TEST_ASSERT_TRUE(subscribe_at - control_at >= BYD_LOCK_SUBSCRIBE_AFTER_AUTH_MS);
  TEST_ASSERT_TRUE(subscribe_at - (control_at + plan.ack_delay) >= BYD_LOCK_SUBSCRIBE_DELAY_MS);
  // Ends as soon as the pair is stable, not at the 3200 ms window end.
  TEST_ASSERT_TRUE(b.result_at - subscribe_at >= 170);
  TEST_ASSERT_TRUE(b.result_at - subscribe_at <= 260);
  TEST_ASSERT_TRUE(b.last.elapsed_ms < 2500);

  TEST_ASSERT_EQUAL_INT(1, b.lock_events);
  TEST_ASSERT_TRUE(b.last_lock.valid);
  TEST_ASSERT_TRUE(b.last_lock.stable);
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last_lock.state));
  TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_CONFIRMED, static_cast<int>(b.last_lock.reason));
  TEST_ASSERT_TRUE(b.last_lock.reports >= 2);
  TEST_ASSERT_TRUE(b.last_lock.elapsed_ms == b.last.elapsed_ms);

  byd_lock_info_t stored = {};
  TEST_ASSERT_TRUE(byd_controller_last_lock_state(&b.ctl, &stored));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(stored.state));
  TEST_ASSERT_TRUE(stored.valid);
}

static void test_legacy_lock_verify_mismatch_and_ack_only(void) {
  {
    // Stable reports in the opposite direction: the window runs to 3200 ms
    // after the ack and ends with STATUS_MISMATCH / verdict Opposite.
    Bench b;
    LegacyPlan plan;
    plan.ack_delay = 25;
    plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
      const int delays[] = {300, 450, 950, 1450, 1950, 2300};
      for (int d : delays) m.schedule_notification(d, make_lock_report(0x10));
    };
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_MISMATCH);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_OPPOSITE, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3900);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 4800);
    TEST_ASSERT_EQUAL_INT(1, b.lock_events);
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last_lock.state));
    TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_MISMATCH, static_cast<int>(b.last_lock.reason));
  }
  {
    // A single report does not make a stable pair; verdict stays unverified.
    Bench b;
    LegacyPlan plan;
    plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
      m.schedule_notification(100, make_lock_report(0x0f));
    };
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_EQUAL_INT(1, b.lock_events);
    TEST_ASSERT_FALSE(b.last_lock.valid);
    TEST_ASSERT_FALSE(b.last_lock.stable);
    TEST_ASSERT_EQUAL_INT(BYD_REASON_ACK_ONLY, static_cast<int>(b.last_lock.reason));
  }
}

static void test_legacy_verify_reports_before_ack_ignored(void) {
  // A good pair arriving before the control receipt must not count: the
  // receipt boundary discards everything at or before the ack.
  Bench b;
  LegacyPlan plan;
  plan.ack_delay = 200;
  plan.on_control_write = [&b](uint8_t) {
    b.link.schedule_notification(10, make_lock_report(0x0f));
    b.link.schedule_notification(30, make_lock_report(0x0f));
  };
  plan.on_lock_subscribe = [](MockBydLink&, size_t, uint8_t) {};
  start_legacy(b, plan);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
  TEST_ASSERT_EQUAL_INT(1, b.lock_events);
  TEST_ASSERT_FALSE(b.last_lock.valid);
  TEST_ASSERT_TRUE(b.last_lock.reports >= 2);
}

static void test_legacy_verify_subscribe_waits_for_slow_ack(void) {
  // When the ack arrives after the 800 ms auth gate, the subscription waits
  // 65 ms after the receipt instead of firing at auth + 800.
  Bench b;
  LegacyPlan plan;
  plan.ack_delay = 1000;
  int64_t control_at = 0;
  int64_t subscribe_at = 0;
  plan.on_control_write = [&control_at](uint8_t) { control_at = g_now; };
  plan.on_lock_subscribe = [&subscribe_at](MockBydLink&, size_t, uint8_t) { subscribe_at = g_now; };
  start_legacy(b, plan);
  unlock_and_run(b);
  assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
  int64_t ack_at = control_at + plan.ack_delay;
  TEST_ASSERT_TRUE(ack_at > control_at + BYD_LOCK_SUBSCRIBE_AFTER_AUTH_MS);
  TEST_ASSERT_TRUE(subscribe_at >= ack_at + BYD_LOCK_SUBSCRIBE_DELAY_MS);
  TEST_ASSERT_TRUE(subscribe_at <= ack_at + BYD_LOCK_SUBSCRIBE_DELAY_MS + 20);
  TEST_ASSERT_TRUE(b.last.elapsed_ms >= 4100);
  TEST_ASSERT_TRUE(b.last.elapsed_ms < 5000);
}

static void test_dk_lock_verify_confirmed_and_mismatch(void) {
  {
    Bench b;
    DkPlan plan;
    plan.ack_delay = 30;
    int64_t control_at = 0;
    int64_t subscribe_at = 0;
    plan.on_control_write = [&control_at](uint8_t) { control_at = g_now; };
    plan.on_lock_subscribe = [&subscribe_at](MockBydLink& m, size_t, uint8_t) {
      subscribe_at = g_now;
      m.schedule_notification(60, make_lock_report(0x0f));
      m.schedule_notification(180, make_lock_report(0x0f));
    };
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_EQUAL_INT(5, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(subscribe_at - control_at >= BYD_LOCK_SUBSCRIBE_AFTER_AUTH_MS);
    TEST_ASSERT_TRUE(b.result_at - subscribe_at >= 180);
    TEST_ASSERT_TRUE(b.result_at - subscribe_at <= 270);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 2600);
    TEST_ASSERT_EQUAL_INT(1, b.lock_events);
    TEST_ASSERT_TRUE(b.last_lock.valid);
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last_lock.state));
    TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_CONFIRMED, static_cast<int>(b.last_lock.reason));
  }
  {
    Bench b;
    DkPlan plan;
    plan.ack_delay = 30;
    plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
      const int delays[] = {300, 450, 950, 1450, 1950, 2300};
      for (int d : delays) m.schedule_notification(d, make_lock_report(0x10));
    };
    start_dk(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_MISMATCH);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_OPPOSITE, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_EQUAL_INT(5, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3500);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 4400);
    TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_MISMATCH, static_cast<int>(b.last_lock.reason));
  }
}

static void test_read_only_confirmed_legacy_and_dk(void) {
  {
    Bench b;
    LegacyPlan plan;
    plan.read_only = true;
    plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
      m.schedule_notification(60, make_lock_report(0x0f));
      m.schedule_notification(180, make_lock_report(0x0f));
    };
    start_legacy(b, plan);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_request_lock_state(&b.ctl, 0)));
    TEST_ASSERT_TRUE(run(b));
    TEST_ASSERT_EQUAL_INT(1, b.results);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.result));
    TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_CONFIRMED, static_cast<int>(b.last.reason));
    TEST_ASSERT_EQUAL_UINT8(0, b.last.command);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last.lock_state));
    // Two wake frames + version + KA + UID + PWD + lock subscribe; no control frame.
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, b.lock_events);
    TEST_ASSERT_TRUE(b.last_lock.valid);
    TEST_ASSERT_TRUE(b.last_lock.stable);
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last_lock.state));
    TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_CONFIRMED, static_cast<int>(b.last_lock.reason));
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 2600);
    byd_lock_info_t stored = {};
    TEST_ASSERT_TRUE(byd_controller_last_lock_state(&b.ctl, &stored));
    TEST_ASSERT_TRUE(stored.valid);
  }
  {
    Bench b;
    DkPlan plan;
    plan.read_only = true;
    plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
      m.schedule_notification(60, make_lock_report(0x10));
      m.schedule_notification(180, make_lock_report(0x10));
    };
    start_dk(b, plan);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_request_lock_state(&b.ctl, 0)));
    TEST_ASSERT_TRUE(run(b));
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.result));
    TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_CONFIRMED, static_cast<int>(b.last.reason));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
    // wake + D6 + D8 + lock subscribe; no control frame.
    TEST_ASSERT_EQUAL_INT(4, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, b.lock_events);
    TEST_ASSERT_TRUE(b.last_lock.valid);
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last_lock.state));
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 2600);
  }
}

static void test_read_only_timeout_and_clamp(void) {
  {
    // Default timeout (0 -> 6000 ms): no reports, ends at the work deadline
    // (task deadline minus the 250 ms close reserve) with ACK_ONLY.
    Bench b;
    LegacyPlan plan;
    plan.read_only = true;
    plan.on_lock_subscribe = [](MockBydLink&, size_t, uint8_t) {};
    start_legacy(b, plan);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_request_lock_state(&b.ctl, 0)));
    TEST_ASSERT_TRUE(run(b));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, b.lock_events);
    TEST_ASSERT_FALSE(b.last_lock.valid);
    TEST_ASSERT_FALSE(b.last_lock.stable);
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNKNOWN, static_cast<int>(b.last_lock.state));
    TEST_ASSERT_EQUAL_INT(BYD_REASON_ACK_ONLY, static_cast<int>(b.last_lock.reason));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 5650);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 6400);
  }
  {
    // Timeout below 1000 ms is clamped: the 1000 ms budget expires before the
    // 800 ms post-auth gate can allow a subscription.
    Bench b;
    LegacyPlan plan;
    plan.read_only = true;
    plan.on_lock_subscribe = [](MockBydLink&, size_t, uint8_t) {};
    start_legacy(b, plan);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_request_lock_state(&b.ctl, 1)));
    TEST_ASSERT_TRUE(run(b));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 700);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 1100);
  }
}

static void test_read_only_queued_behind_command(void) {
  Bench b;
  LegacyPlan plan;
  plan.task_read_only = {false, true};
  plan.control_cmds = {BYD_CMD_UNLOCK};
  plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
    m.schedule_notification(60, make_lock_report(0x0f));
    m.schedule_notification(180, make_lock_report(0x0f));
  };
  start_legacy(b, plan);

  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                        static_cast<int>(byd_controller_request_lock_state(&b.ctl, 0)));
  TEST_ASSERT_TRUE(byd_controller_busy(&b.ctl));
  TEST_ASSERT_TRUE(run(b, 15000));

  TEST_ASSERT_EQUAL_INT(2, b.results);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.result_cmds[0]);
  TEST_ASSERT_EQUAL_UINT8(0, b.result_cmds[1]);
  TEST_ASSERT_EQUAL_INT(BYD_REASON_STATUS_CONFIRMED, static_cast<int>(b.last.reason));
  TEST_ASSERT_EQUAL_INT(2, b.lock_events);
  TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.discover_calls.size()));
  TEST_ASSERT_EQUAL_INT(2, b.link.disconnect_call_count);
  TEST_ASSERT_EQUAL_INT(8 + 7, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));
}

// ---------------------------------------------------------------------------
// Fuzz: random link behaviour, replies, disturbances and cancel
// ---------------------------------------------------------------------------

static uint32_t fuzz_next(uint32_t& state) {
  state = state * 1664525u + 1013904223u;
  return state >> 8;
}

static void test_fuzz_random_sequences_converge(void) {
  uint32_t seed = 0x00c0ffeeu;
  for (int trial = 0; trial < 12; ++trial) {
    Bench b;
    b.init();
    bool use_legacy = ((seed >> 3) & 1) != 0;
    bool use_dk = ((seed >> 4) & 1) != 0;
    if (!use_legacy && !use_dk) use_legacy = true;
    if (use_legacy) {
      byd_legacy_key_t lk = legacy_key();
      TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &lk));
    }
    if (use_dk) {
      byd_dk_key_t dk = dk_key();
      TEST_ASSERT_TRUE(byd_controller_set_dk_key(&b.ctl, &dk));
    }
    if ((seed >> 5) & 1) {
      byd_key_family_t pref = ((seed >> 6) & 1) ? BYD_KEY_LEGACY : BYD_KEY_DK;
      if ((pref == BYD_KEY_LEGACY && use_legacy) || (pref == BYD_KEY_DK && use_dk)) {
        byd_controller_set_preferred_family(&b.ctl, pref);
      }
    }

    b.link.auto_connect = ((seed >> 7) & 3) != 0;
    b.link.connect_delay_ms = static_cast<int64_t>((seed >> 9) % 40);
    b.link.connect_status = ((seed >> 11) & 7) == 0 ? BYD_LINK_ERR_FAILED : BYD_LINK_OK;
    b.link.auto_discover = ((seed >> 14) & 3) != 0;
    b.link.discover_delay_ms = static_cast<int64_t>((seed >> 16) % 30);
    b.link.discover_status = ((seed >> 18) & 7) == 0 ? BYD_LINK_ERR_NOT_FOUND : BYD_LINK_OK;
    if (((seed >> 21) & 7) == 0) b.link.tx_handle = 0;
    b.link.auto_subscribe = ((seed >> 24) & 3) != 0;
    b.link.subscribe_delay_ms = static_cast<int64_t>((seed >> 26) % 30);
    b.link.subscribe_status = ((seed >> 28) & 7) == 0 ? BYD_LINK_ERR_FAILED : BYD_LINK_OK;
    b.link.auto_write_done = ((seed >> 30) & 3) != 0;
    b.link.auto_disconnect = (trial % 3) != 0;
    b.link.disconnect_delay_ms = trial % 25;

    auto rng = std::make_shared<uint32_t>(seed + 0x9e3779b9u * static_cast<uint32_t>(trial + 1));
    b.link.on_write = [rng](MockBydLink& m, size_t index, const MockBydLink::WriteCall& call) {
      uint32_t r = fuzz_next(*rng);
      if (r & 1) return;
      int64_t delay = static_cast<int64_t>((r >> 2) % 80);
      switch ((r >> 9) % 7) {
        case 0:
          m.schedule_notification(delay, make_legacy_version(1));
          break;
        case 1:
          m.schedule_notification(delay, make_legacy_ka(0x8001, 0));
          break;
        case 2:
          m.schedule_notification(delay, make_legacy_auth(BYD_LEGACY_AUTH_UID, 1));
          break;
        case 3:
          m.schedule_notification(delay, make_legacy_auth(BYD_LEGACY_AUTH_PWD, 1));
          break;
        case 4:
          m.schedule_notification(delay, make_dk_d6(1, 1));
          break;
        case 5:
          m.schedule_notification(delay, make_dk_d8(1));
          break;
        default: {
          Bytes junk(static_cast<size_t>((r >> 4) % 24));
          uint32_t v = r;
          for (size_t i = 0; i < junk.size(); ++i) junk[i] = static_cast<uint8_t>(fuzz_next(v));
          if (call.data.size() >= 3 && call.data[0] == 0x5a && call.data[2] == 0x05) {
            junk = make_ack(BYD_CMD_UNLOCK, 1);
          } else if (call.data.size() >= 3 && call.data[0] == 0x5b && call.data[2] == 0x05) {
            junk = make_ack(BYD_CMD_UNLOCK, 1);
          }
          m.schedule_notification(delay, junk);
          break;
        }
      }
      (void)index;
    };

    for (int i = 0; i < 3; ++i) {
      int64_t due = static_cast<int64_t>(fuzz_next(seed) % 2500) + 1;
      uint32_t r = fuzz_next(seed);
      if ((r & 3) == 0) {
        BydLinkEvent ev = {};
        ev.type = (r & 4) ? BydLinkEventType::Error : BydLinkEventType::LinkDown;
        ev.status = BYD_LINK_ERR_NOT_CONNECTED;
        ev.conn = 1;
        b.link.schedule(due, [&b, ev]() { b.link.injectEvent(ev); });
      } else {
        Bytes junk(static_cast<size_t>(1 + (r % 20)));
        for (auto& byte : junk) byte = static_cast<uint8_t>(fuzz_next(seed));
        b.link.schedule(due, [&b, junk]() { b.link.pushNotification(junk.data(), junk.size()); });
      }
    }

    int requests = 1 + static_cast<int>(fuzz_next(seed) % 2);
    for (int i = 0; i < requests; ++i) {
      byd_request_t req = {};
      req.kind = BYD_TASK_COMMAND;
      req.cmd = i == 0 ? BYD_CMD_UNLOCK : BYD_CMD_AC_ON;
      byd_accept_t a = byd_controller_submit(&b.ctl, &req);
      TEST_ASSERT_TRUE(a == BYD_ACCEPT_ACCEPTED || a == BYD_ACCEPT_QUEUE_FULL);
    }

    int64_t limit = g_now + BYD_SESSION_MS * 2 + 3000;
    uint32_t poll_rng = seed ^ 0x51u;
    while (byd_controller_busy(&b.ctl) && g_now < limit) {
      byd_controller_poll(&b.ctl);
      uint32_t r = fuzz_next(poll_rng);
      if ((r & 0x3ff) == 0) byd_controller_cancel(&b.ctl);
      if ((r & 0x7ff) == 1) {
        BydLinkEvent ev = {};
        ev.type = (r & 2) ? BydLinkEventType::Error : BydLinkEventType::LinkDown;
        ev.status = BYD_LINK_ERR_BTSTACK;
        ev.conn = 1;
        b.link.injectEvent(ev);
      }
      ++g_now;
    }
    if (byd_controller_busy(&b.ctl)) {
      byd_controller_cancel(&b.ctl);
      int64_t grace = g_now + BYD_CLOSE_MAX_MS + 3000;
      while (byd_controller_busy(&b.ctl) && g_now < grace) {
        byd_controller_poll(&b.ctl);
        ++g_now;
      }
    }
    TEST_ASSERT_FALSE(byd_controller_busy(&b.ctl));
    TEST_ASSERT_EQUAL_INT(BYD_STATE_IDLE, static_cast<int>(byd_controller_state(&b.ctl)));
    TEST_ASSERT_FALSE(b.ctl.in_poll);
    TEST_ASSERT_TRUE(b.results <= 2);
    seed = fuzz_next(seed);
  }
}

// ---------------------------------------------------------------------------
// Phase 3: composite sequences, AC follow-up, retries, rebuild and GATT cache
// ---------------------------------------------------------------------------

static void install_lock_reports(WriteScript& script, uint8_t value) {
  script.on_subscribe = [value](MockBydLink& m) {
    const int delays[] = {60, 180, 300, 450, 950, 1450, 1950, 2300};
    for (int d : delays) m.schedule_notification(d, make_lock_report(value));
  };
}

static void test_legacy_composite_lock_sequence(void) {
  {
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_CLOSE_WINDOWS},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    opt.lock_step_ms = 380;

    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_UINT8(BYD_CMD_LOCK, b.last.command);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_FALSE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_FALSE(b.last.cached);

    TEST_ASSERT_EQUAL_INT(10, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
    const uint8_t expected[] = {BYD_CMD_POWER_OFF, BYD_CMD_LOCK, BYD_CMD_CLOSE_WINDOWS};
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 3);

    // PRE -> PRIMARY waits the 380 ms settle, and PRIMARY -> POST waits the
    // same settle after the lock verification completes.
    int64_t pre_to_primary = script.at[7] - script.at[6];
    TEST_ASSERT_TRUE(pre_to_primary >= 380);
    TEST_ASSERT_TRUE(pre_to_primary <= 380 + 80);
    int64_t subscribe_to_post = script.at[9] - script.at[8];
    TEST_ASSERT_TRUE(subscribe_to_post >= 180 + 380 - 10);
    TEST_ASSERT_TRUE(subscribe_to_post <= 180 + 380 + 80);
    TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_SEQUENCE_WAIT));
  }
  {
    // Custom power/window command codes are honored and appear in gate order.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF_ALT},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_CLOSE_WINDOWS_ALT},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    opt.power_cmd = BYD_CMD_POWER_OFF_ALT;
    opt.window_cmd = BYD_CMD_CLOSE_WINDOWS_ALT;
    opt.lock_step_ms = 380;

    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_INT(10, static_cast<int>(b.link.write_calls.size()));
    const uint8_t expected[] = {BYD_CMD_POWER_OFF_ALT, BYD_CMD_LOCK, BYD_CMD_CLOSE_WINDOWS_ALT};
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 3);
  }
}

static void test_legacy_composite_post_skip(void) {
  {
    // Primary rejected: result is the primary rejection, POST is skipped.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK, 5},
        {WriteScript::Subscribe},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_REJECTED, BYD_REASON_ACK_REJECTED);
    TEST_ASSERT_EQUAL_UINT8(5, b.last.reject_code);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_UNVERIFIED, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
  }
  {
    // Lock state mismatch: main result is OK/STATUS_MISMATCH, window POST runs
    // only for a confirmed match, so it is skipped.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_MISMATCH);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_OPPOSITE, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
  }
  {
    // Link loss before PRE finishes aborts the sequence with LINK_UNAVAILABLE;
    // composite tasks are never retried.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    auto base = b.link.on_write;
    b.link.on_write = [base](MockBydLink& m, size_t idx, const MockBydLink::WriteCall& call) {
      base(m, idx, call);
      if (idx == 6) {
        BydLinkEvent ev = {};
        ev.type = BydLinkEventType::LinkDown;
        ev.status = BYD_LINK_ERR_NOT_CONNECTED;
        ev.conn = 1;
        m.schedule_event(10, ev);
      }
    };
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8(BYD_CMD_POWER_OFF, gate.cmds[0]);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
  }
}

static void test_legacy_unlock_ac_after(void) {
  {
    // Unlock confirmed -> AC_ON is sent on the same connection right after
    // verification (no 380 ms settle) and recorded separately.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_UINT8(BYD_CMD_UNLOCK, b.last.command);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_UNLOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    const uint8_t expected[] = {BYD_CMD_UNLOCK, BYD_CMD_AC_ON};
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 2);
    int64_t subscribe_to_ac = script.at[8] - script.at[7];
    TEST_ASSERT_TRUE(subscribe_to_ac >= 170);
    TEST_ASSERT_TRUE(subscribe_to_ac <= 300);
  }
  {
    // AC rejected: main unlock stays OK, ac_result records the rejection.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON, 5},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_UINT8(0, b.last.reject_code);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_REJECTED, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // AC write result unknown: main unlock stays OK, ac_result is TX_NO_ACK.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    b.link.write_responses[8] = write_resp(true, BYD_LINK_ERR_TIMEOUT, true, 10);
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_TX_NO_ACK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Lock state mismatch after unlock: the AC follow-up is skipped.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_MISMATCH);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_OPPOSITE, static_cast<int>(b.last.verdict));
    TEST_ASSERT_FALSE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Cancelling after TX keeps the unlock result but suppresses the follow-up.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},
        {WriteScript::Wake7},
        {WriteScript::Version},
        {WriteScript::Ka},
        {WriteScript::Uid},
        {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    auto base = b.link.on_write;
    b.link.on_write = [base, &b](MockBydLink& m, size_t idx,
                                 const MockBydLink::WriteCall& call) {
      base(m, idx, call);
      if (idx == 6) byd_controller_cancel(&b.ctl);
    };
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_FALSE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
  }
}

static void test_legacy_retry_rules(void) {
  {
    // Connect fails once: FailBeforeTx is retried after 250 ms and succeeds.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    int connects = 0;
    b.link.connect_delay_ms = 5;
    b.link.on_connect = [&connects](MockBydLink& m, const MockBydLink::ConnectCall&) {
      connects++;
      m.connect_status = connects == 1 ? BYD_LINK_ERR_FAILED : BYD_LINK_OK;
    };
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, b.link.disconnect_call_count);
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3500);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 5000);
  }
  {
    // Subscribe fails once: retry rebuilds the connection and succeeds.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    int subs = 0;
    b.link.on_subscribe = [&subs](MockBydLink& m, const MockBydLink::SubscribeCall&) {
      subs++;
      m.subscribe_status = subs == 1 ? BYD_LINK_ERR_FAILED : BYD_LINK_OK;
    };
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 3500);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 5000);
  }
  {
    // Budget exhausted: the first failure lands too late for a retry.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.auto_connect = false;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_TRUE(poll_until(b, [&b]() { return b.link.connect_calls.size() >= 1; }, 500));
    g_now += 11000;
    TEST_ASSERT_TRUE(run(b));
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 11000);
  }
  {
    // Only one retry: both connect attempts time out.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.auto_connect = false;
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_TIMEOUT);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= 12000);
    TEST_ASSERT_TRUE(b.last.elapsed_ms < 13000);
  }
  {
    // Composite tasks never retry, even when the failure is retryable.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    b.link.connect_status = BYD_LINK_ERR_FAILED;
    b.link.connect_delay_ms = 5;
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b));
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_CONNECT_FAILED);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Authentication rejection is not retryable.
    Bench b;
    LegacyPlan plan;
    plan.e2_status = 0;
    start_legacy(b, plan);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_AUTH_REJECTED, BYD_REASON_AUTH_REJECTED);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // TxNoAck (possibly sent) never retries.
    Bench b;
    LegacyPlan plan;
    plan.send_ack = false;
    start_legacy(b, plan);
    auto base = b.link.on_write;
    b.link.on_write = [base](MockBydLink& m, size_t idx, const MockBydLink::WriteCall& call) {
      base(m, idx, call);
      if (idx == 6) {
        BydLinkEvent ev = {};
        ev.type = BydLinkEventType::LinkDown;
        ev.status = BYD_LINK_ERR_NOT_CONNECTED;
        ev.conn = 1;
        m.schedule_event(20, ev);
      }
    };
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_TX_NO_ACK, BYD_REASON_NO_ACK);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  }
}

static void test_dk_composite_and_ac_after(void) {
  {
    // DK lock: power off -> settle -> lock -> verify -> settle -> windows.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::DkWake},
        {WriteScript::D6},
        {WriteScript::D8},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_CLOSE_WINDOWS},
    };
    install_lock_reports(script, 0x10);
    start_dk_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    opt.lock_step_ms = 380;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
    TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    const uint8_t expected[] = {BYD_CMD_POWER_OFF, BYD_CMD_LOCK, BYD_CMD_CLOSE_WINDOWS};
    TEST_ASSERT_EQUAL_INT(3, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 3);
    int64_t pre_to_primary = script.at[4] - script.at[3];
    TEST_ASSERT_TRUE(pre_to_primary >= 380);
    TEST_ASSERT_TRUE(pre_to_primary <= 380 + 80);
    int64_t subscribe_to_post = script.at[6] - script.at[5];
    TEST_ASSERT_TRUE(subscribe_to_post >= 180 + 380 - 10);
    TEST_ASSERT_TRUE(subscribe_to_post <= 180 + 380 + 80);
    TEST_ASSERT_TRUE(has_stage(b, BYD_STAGE_SEQUENCE_WAIT));
  }
  {
    // DK unlock with AC follow-up sent immediately after verification.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::DkWake},
        {WriteScript::D6},
        {WriteScript::D8},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON},
    };
    install_lock_reports(script, 0x0f);
    start_dk_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
    const uint8_t expected[] = {BYD_CMD_UNLOCK, BYD_CMD_AC_ON};
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 2);
    int64_t subscribe_to_ac = script.at[5] - script.at[4];
    TEST_ASSERT_TRUE(subscribe_to_ac >= 170);
    TEST_ASSERT_TRUE(subscribe_to_ac <= 300);
  }
}

static void test_dk_rebuild_and_budget(void) {
  {
    // Cache hit, control write fails with NOT_CONNECTED before TX: reopen the
    // connection (cache invalidated, full discover), reauthenticate and resend.
    Bench b;
    DkPlan plan;
    start_dk(b, plan);
    CacheStore cache;
    byd_dk_key_t key = dk_key();
    cache.preload(BYD_KEY_DK, key.addr_type, key.mac, 0x31, 0x32, 0x33);
    install_cache(b, cache);
    b.link.write_responses[3] = write_resp(true, BYD_LINK_ERR_NOT_CONNECTED, false, 10);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_FALSE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_HEX16(0x33, b.link.subscribe_calls[0].cccd_handle);
    TEST_ASSERT_EQUAL_HEX16(b.link.cccd_handle, b.link.subscribe_calls[1].cccd_handle);
    TEST_ASSERT_EQUAL_HEX16(0x31, b.link.write_calls[0].tx_handle);
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.invalidates);
    TEST_ASSERT_EQUAL_INT(1, cache.hits);
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
    TEST_ASSERT_EQUAL_INT(2, cache.loads);
  }
  {
    // Rebuild happens at most once; a second pre-TX failure is final.
    Bench b;
    DkPlan plan;
    start_dk(b, plan);
    CacheStore cache;
    byd_dk_key_t key = dk_key();
    cache.preload(BYD_KEY_DK, key.addr_type, key.mac, 0x31, 0x32, 0x33);
    install_cache(b, cache);
    b.link.write_responses[3] = write_resp(true, BYD_LINK_ERR_NOT_CONNECTED, false, 10);
    b.link.write_responses[7] = write_resp(true, BYD_LINK_ERR_NOT_CONNECTED, false, 10);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_LINK_UNAVAILABLE);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.invalidates);
  }
  {
    // Not enough budget left: no rebuild, POST is dropped and the primary
    // result is returned.
    Bench b;
    DkPlan plan;
    plan.control_cmds = {BYD_CMD_LOCK};
    plan.on_lock_subscribe = [](MockBydLink& m, size_t, uint8_t) {
      m.schedule_notification(60, make_lock_report(0x10));
      m.schedule_notification(180, make_lock_report(0x10));
    };
    start_dk(b, plan);
    CacheStore cache;
    byd_dk_key_t key = dk_key();
    cache.preload(BYD_KEY_DK, key.addr_type, key.mac, 0x31, 0x32, 0x33);
    install_cache(b, cache);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.close_windows = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(poll_until(b, [&b]() { return has_stage(b, BYD_STAGE_SEQUENCE_WAIT); }, 8000));
    g_now = b.ctl.task_start_ms + 14600;
    BydLinkEvent ev = {};
    ev.type = BydLinkEventType::LinkDown;
    ev.status = BYD_LINK_ERR_NOT_CONNECTED;
    ev.conn = 1;
    b.link.injectEvent(ev);
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(5, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.invalidates);
    TEST_ASSERT_FALSE(b.last.cached);
  }
}

static void test_gatt_cache_legacy(void) {
  {
    // First session saves handles after auth; the second task hits the cache
    // and skips discovery.
    Bench b;
    LegacyPlan plan;
    plan.control_cmds = {BYD_CMD_UNLOCK, BYD_CMD_UNLOCK};
    start_legacy(b, plan);
    CacheStore cache;
    install_cache(b, cache);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_TRUE(run(b, 12000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_FALSE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
    TEST_ASSERT_EQUAL_INT(1, cache.loads);
    TEST_ASSERT_EQUAL_INT(0, cache.hits);
    TEST_ASSERT_EQUAL_INT(0, cache.invalidates);
    TEST_ASSERT_TRUE(cache.has);
    byd_legacy_key_t key = legacy_key();
    TEST_ASSERT_EQUAL_INT(BYD_KEY_LEGACY, static_cast<int>(cache.key.family));
    TEST_ASSERT_EQUAL_UINT8(key.addr_type, cache.key.addr_type);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(key.mac, cache.key.mac, BYD_MAC_LEN);
    TEST_ASSERT_EQUAL_HEX16(b.link.tx_handle, cache.handles.tx_handle);
    TEST_ASSERT_EQUAL_HEX16(b.link.rx_handle, cache.handles.rx_handle);
    TEST_ASSERT_EQUAL_HEX16(b.link.cccd_handle, cache.handles.cccd_handle);

    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_TRUE(run(b, 12000));
    TEST_ASSERT_EQUAL_INT(2, b.results);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.result));
    TEST_ASSERT_TRUE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
    TEST_ASSERT_EQUAL_INT(2, cache.loads);
    TEST_ASSERT_EQUAL_INT(1, cache.hits);
  }
  {
    // Cache hit uses cached handles, skips discovery, and reports cached=true.
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    CacheStore cache;
    byd_legacy_key_t key = legacy_key();
    cache.preload(BYD_KEY_LEGACY, key.addr_type, key.mac, 0x51, 0x52, 0x53);
    install_cache(b, cache);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_TRUE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_HEX16(0x53, b.link.subscribe_calls[0].cccd_handle);
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    for (const auto& call : b.link.write_calls) {
      TEST_ASSERT_EQUAL_HEX16(0x51, call.tx_handle);
    }
    TEST_ASSERT_EQUAL_INT(0, cache.stores);
    TEST_ASSERT_EQUAL_INT(0, cache.invalidates);
    TEST_ASSERT_EQUAL_INT(1, cache.hits);
  }
  {
    // Cached handles fail version validation: invalidate and retry once with
    // a full discovery.
    Bench b;
    LegacyPlan plan;
    plan.task_version_status = {0, 1};
    start_legacy(b, plan);
    CacheStore cache;
    byd_legacy_key_t key = legacy_key();
    cache.preload(BYD_KEY_LEGACY, key.addr_type, key.mac, 0x51, 0x52, 0x53);
    install_cache(b, cache);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_FALSE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_INT(11, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.invalidates);
    TEST_ASSERT_EQUAL_INT(2, cache.loads);
    TEST_ASSERT_EQUAL_INT(1, cache.hits);
    // The retry stored fresh handles after a full discovery.
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
  }
  {
    // Subscribe fails on cached handles: invalidate and retry (single command).
    Bench b;
    LegacyPlan plan;
    start_legacy(b, plan);
    int subs = 0;
    b.link.on_subscribe = [&subs](MockBydLink& m, const MockBydLink::SubscribeCall&) {
      subs++;
      m.subscribe_status = subs == 1 ? BYD_LINK_ERR_FAILED : BYD_LINK_OK;
    };
    CacheStore cache;
    byd_legacy_key_t key = legacy_key();
    cache.preload(BYD_KEY_LEGACY, key.addr_type, key.mac, 0x51, 0x52, 0x53);
    install_cache(b, cache);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_FALSE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_HEX16(0x53, b.link.subscribe_calls[0].cccd_handle);
    TEST_ASSERT_EQUAL_HEX16(b.link.cccd_handle, b.link.subscribe_calls[1].cccd_handle);
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.invalidates);
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
  }
}

static void test_gatt_cache_dk(void) {
  {
    // First session stores handles after D8; second task uses them and skips
    // discovery.
    Bench b;
    DkPlan plan;
    plan.control_cmds = {BYD_CMD_UNLOCK, BYD_CMD_UNLOCK};
    start_dk(b, plan);
    CacheStore cache;
    install_cache(b, cache);
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_TRUE(run(b, 12000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_FALSE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
    TEST_ASSERT_EQUAL_INT(1, cache.loads);
    TEST_ASSERT_EQUAL_INT(0, cache.hits);
    byd_dk_key_t key = dk_key();
    TEST_ASSERT_TRUE(cache.has);
    TEST_ASSERT_EQUAL_INT(BYD_KEY_DK, static_cast<int>(cache.key.family));
    TEST_ASSERT_EQUAL_UINT8(key.addr_type, cache.key.addr_type);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(key.mac, cache.key.mac, BYD_MAC_LEN);
    TEST_ASSERT_EQUAL_HEX16(b.link.tx_handle, cache.handles.tx_handle);

    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_unlock(&b.ctl, nullptr)));
    TEST_ASSERT_TRUE(run(b, 12000));
    TEST_ASSERT_EQUAL_INT(2, b.results);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.result));
    TEST_ASSERT_TRUE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.stores);
    TEST_ASSERT_EQUAL_INT(2, cache.loads);
    TEST_ASSERT_EQUAL_INT(1, cache.hits);
  }
  {
    // Cache hit uses cached handles and skips discovery.
    Bench b;
    DkPlan plan;
    start_dk(b, plan);
    CacheStore cache;
    byd_dk_key_t key = dk_key();
    cache.preload(BYD_KEY_DK, key.addr_type, key.mac, 0x61, 0x62, 0x63);
    install_cache(b, cache);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_OK, BYD_REASON_ACK_ONLY);
    TEST_ASSERT_TRUE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_HEX16(0x63, b.link.subscribe_calls[0].cccd_handle);
    TEST_ASSERT_EQUAL_INT(5, static_cast<int>(b.link.write_calls.size()));
    for (const auto& call : b.link.write_calls) {
      TEST_ASSERT_EQUAL_HEX16(0x61, call.tx_handle);
    }
    TEST_ASSERT_EQUAL_INT(0, cache.stores);
    TEST_ASSERT_EQUAL_INT(0, cache.invalidates);
    TEST_ASSERT_EQUAL_INT(1, cache.hits);
  }
  {
    // Subscribe failure on cached handles invalidates the cache.
    Bench b;
    DkPlan plan;
    start_dk(b, plan);
    b.link.subscribe_status = BYD_LINK_ERR_FAILED;
    CacheStore cache;
    byd_dk_key_t key = dk_key();
    cache.preload(BYD_KEY_DK, key.addr_type, key.mac, 0x61, 0x62, 0x63);
    install_cache(b, cache);
    unlock_and_run(b);
    assert_result(b, BYD_RESULT_FAIL_BEFORE_TX, BYD_REASON_SUBSCRIBE_FAILED);
    TEST_ASSERT_FALSE(b.last.cached);
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.discover_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
    TEST_ASSERT_EQUAL_HEX16(0x63, b.link.subscribe_calls[0].cccd_handle);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, cache.invalidates);
    TEST_ASSERT_EQUAL_INT(0, cache.stores);
    TEST_ASSERT_FALSE(cache.has);
  }
}


// ---------------------------------------------------------------------------
// 0x41 lock rejection retry and configurable composite step delay
// ---------------------------------------------------------------------------

static void legacy_retry_script(WriteScript& script, bool with_close_windows) {
  script.steps = {
      {WriteScript::Wake7},
      {WriteScript::Wake7},
      {WriteScript::Version},
      {WriteScript::Ka},
      {WriteScript::Uid},
      {WriteScript::Pwd},
      {WriteScript::Control, BYD_CMD_POWER_OFF},
      {WriteScript::Control, BYD_CMD_LOCK, BYD_LOCK_REJECT_CODE_41},
      {WriteScript::Subscribe},
      {WriteScript::Control, BYD_CMD_LOCK, 1},
      {WriteScript::Subscribe},
  };
  if (with_close_windows) script.steps.push_back({WriteScript::Control, BYD_CMD_CLOSE_WINDOWS});
}

static void test_legacy_lock_41_retry_success(void) {
  Bench b;
  WriteScript script;
  legacy_retry_script(script, true);
  int sub = 0;
  script.on_subscribe = [&sub](MockBydLink& m) {
    const uint8_t value = sub++ == 0 ? 0x0f : 0x10;
    m.schedule_notification(50, make_lock_report(value));
    m.schedule_notification(170, make_lock_report(value));
  };
  start_legacy_script(b, script);
  GateRecorder gate;
  byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
  byd_lock_options_t opt = {};
  opt.power_off = true;
  opt.close_windows = true;
  opt.lock_step_ms = 500;
  opt.retry_lock_41 = true;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
  TEST_ASSERT_TRUE(run(b, 30000));

  assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_LOCK, b.last.command);
  TEST_ASSERT_EQUAL_UINT8(0, b.last.reject_code);
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
  // 12 writes: auth(2 wake+version+ka+uid+pwd), power off, lock(reject),
  // subscribe, lock(retry), subscribe, close windows. No second power off.
  TEST_ASSERT_EQUAL_INT(12, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
  const uint8_t expected[] = {BYD_CMD_POWER_OFF, BYD_CMD_LOCK, BYD_CMD_LOCK,
                              BYD_CMD_CLOSE_WINDOWS};
  TEST_ASSERT_EQUAL_INT(4, static_cast<int>(gate.cmds.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 4);
  // The retry waits at least 1 s after the verified "still unlocked" state.
  TEST_ASSERT_TRUE(script.at[9] - script.at[7] >= BYD_LOCK_RETRY_41_MIN_MS);
  // The post step still waits the configured value after the retry verify.
  TEST_ASSERT_TRUE(script.at[11] - script.at[10] >= 500);
  TEST_ASSERT_TRUE(script.at[11] - script.at[10] <= 800);
}

static void test_legacy_lock_41_retry_skipped(void) {
  {
    // Reports already show locked: no retry, the rejection stays final.
    Bench b;
    WriteScript script;
    legacy_retry_script(script, false);
    script.on_subscribe = [](MockBydLink& m) {
      m.schedule_notification(50, make_lock_report(0x10));
      m.schedule_notification(170, make_lock_report(0x10));
    };
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.retry_lock_41 = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_REJECTED, BYD_REASON_ACK_REJECTED);
    TEST_ASSERT_EQUAL_UINT8(BYD_LOCK_REJECT_CODE_41, b.last.reject_code);
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
    const uint8_t expected[] = {BYD_CMD_POWER_OFF, BYD_CMD_LOCK};
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 2);
    TEST_ASSERT_TRUE(b.result_at < script.at[8] + 1200);
  }
  {
    // Option disabled: unlocked reports do not trigger a retry; the regular
    // 3200 ms verification window runs out and the rejection stays final.
    Bench b;
    WriteScript script;
    legacy_retry_script(script, false);
    script.on_subscribe = [](MockBydLink& m) {
      const int delays[] = {60, 180, 300, 450, 950, 1450, 1950, 2300};
      for (int d : delays) m.schedule_notification(d, make_lock_report(0x0f));
    };
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_REJECTED, BYD_REASON_ACK_REJECTED);
    TEST_ASSERT_EQUAL_UINT8(BYD_LOCK_REJECT_CODE_41, b.last.reject_code);
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_TRUE(b.last.elapsed_ms >= BYD_LOCK_VERIFY_MS);
  }
  {
    // A non-unlocked report after the verified pair aborts the pending retry.
    Bench b;
    WriteScript script;
    legacy_retry_script(script, false);
    script.on_subscribe = [](MockBydLink& m) {
      m.schedule_notification(50, make_lock_report(0x0f));
      m.schedule_notification(170, make_lock_report(0x0f));
      m.schedule_notification(400, make_lock_report(0x10));
    };
    start_legacy_script(b, script);
    GateRecorder gate;
    byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.retry_lock_41 = true;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_REJECTED, BYD_REASON_ACK_REJECTED);
    TEST_ASSERT_EQUAL_UINT8(BYD_LOCK_REJECT_CODE_41, b.last.reject_code);
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
    TEST_ASSERT_TRUE(b.result_at - script.at[8] < 900);
  }
}

static void test_dk_lock_41_retry_success(void) {
  Bench b;
  WriteScript script;
  script.steps = {
      {WriteScript::DkWake},
      {WriteScript::D6},
      {WriteScript::D8},
      {WriteScript::Control, BYD_CMD_LOCK, BYD_LOCK_REJECT_CODE_41},
      {WriteScript::Subscribe},
      {WriteScript::Control, BYD_CMD_LOCK, 1},
      {WriteScript::Subscribe},
  };
  int sub = 0;
  script.on_subscribe = [&sub](MockBydLink& m) {
    const uint8_t value = sub++ == 0 ? 0x0f : 0x10;
    m.schedule_notification(50, make_lock_report(value));
    m.schedule_notification(170, make_lock_report(value));
  };
  start_dk_script(b, script);
  GateRecorder gate;
  byd_controller_set_tx_gate(&b.ctl, &GateRecorder::fn, &gate);
  byd_lock_options_t opt = {};
  opt.retry_lock_41 = true;
  TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
  TEST_ASSERT_TRUE(run(b, 30000));
  assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
  TEST_ASSERT_EQUAL_UINT8(BYD_CMD_LOCK, b.last.command);
  TEST_ASSERT_EQUAL_INT(BYD_VERDICT_MATCH, static_cast<int>(b.last.verdict));
  TEST_ASSERT_EQUAL_INT(BYD_LOCK_LOCKED, static_cast<int>(b.last.lock_state));
  TEST_ASSERT_EQUAL_INT(7, static_cast<int>(b.link.write_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.connect_calls.size()));
  TEST_ASSERT_EQUAL_INT(1, static_cast<int>(b.link.subscribe_calls.size()));
  const uint8_t expected[] = {BYD_CMD_LOCK, BYD_CMD_LOCK};
  TEST_ASSERT_EQUAL_INT(2, static_cast<int>(gate.cmds.size()));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, gate.cmds.data(), 2);
  TEST_ASSERT_TRUE(script.at[5] - script.at[3] >= BYD_LOCK_RETRY_41_MIN_MS);
}

static void test_lock_step_ms_timing_and_validation(void) {
  {
    // 1500 ms configured: both composite gaps honor it.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},   {WriteScript::Wake7}, {WriteScript::Version},
        {WriteScript::Ka},      {WriteScript::Uid},   {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_CLOSE_WINDOWS},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    opt.lock_step_ms = 1500;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_EQUAL_INT(10, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(script.at[7] - script.at[6] >= 1500);
    TEST_ASSERT_TRUE(script.at[7] - script.at[6] <= 1620);
    TEST_ASSERT_TRUE(script.at[9] - script.at[8] >= 180 + 1500 - 20);
    TEST_ASSERT_TRUE(script.at[9] - script.at[8] <= 180 + 1500 + 100);
  }
  {
    // 0 disables the extra wait; reply and verification still gate the next step.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},   {WriteScript::Wake7}, {WriteScript::Version},
        {WriteScript::Ka},      {WriteScript::Uid},   {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_POWER_OFF},
        {WriteScript::Control, BYD_CMD_LOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_CLOSE_WINDOWS},
    };
    install_lock_reports(script, 0x10);
    start_legacy_script(b, script);
    byd_lock_options_t opt = {};
    opt.power_off = true;
    opt.close_windows = true;
    opt.lock_step_ms = 0;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    // Immediately after the power-off ack (no 380 ms settle).
    TEST_ASSERT_TRUE(script.at[7] - script.at[6] >= 20);
    TEST_ASSERT_TRUE(script.at[7] - script.at[6] <= 90);
    TEST_ASSERT_EQUAL_INT(10, static_cast<int>(b.link.write_calls.size()));
  }
  {
    // Out-of-range step delay is rejected before touching the link.
    Bench b;
    b.init();
    byd_legacy_key_t key = legacy_key();
    TEST_ASSERT_TRUE(byd_controller_set_legacy_key(&b.ctl, &key));
    byd_lock_options_t opt = {};
    opt.lock_step_ms = BYD_LOCK_STEP_MAX_MS + 1;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_INVALID_ARG,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    opt.lock_step_ms = BYD_LOCK_STEP_MAX_MS;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED,
                          static_cast<int>(byd_controller_lock(&b.ctl, &opt)));
    byd_controller_cancel(&b.ctl);
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(b.link.connect_calls.size()));
  }
}


// ---------------------------------------------------------------------------
// Unlock AC follow-up pre-send gate
// ---------------------------------------------------------------------------

struct AcGateState {
  int calls = 0;
  int allow_at = 1;
  bool deny = false;
  bool wait_forever = false;
  static byd_ac_gate_result_t fn(void* ctx, int64_t deadline_ms) {
    (void)deadline_ms;
    AcGateState* g = static_cast<AcGateState*>(ctx);
    g->calls++;
    if (g->deny) return BYD_AC_GATE_DENY;
    if (g->wait_forever) return BYD_AC_GATE_WAIT;
    return g->calls >= g->allow_at ? BYD_AC_GATE_ALLOW : BYD_AC_GATE_WAIT;
  }
};

static void test_unlock_ac_gate(void) {
  {
    // WAIT twice then ALLOW: the AC frame is written on the same connection.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},   {WriteScript::Wake7}, {WriteScript::Version},
        {WriteScript::Ka},      {WriteScript::Uid},   {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    AcGateState gate;
    gate.allow_at = 3;
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    opt.ac_gate = &AcGateState::fn;
    opt.ac_gate_ctx = &gate;
    opt.ac_gate_wait_ms = 1000;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(gate.calls >= 3);
  }
  {
    // DENY skips AC_ON and keeps the unlock result; AC marked CANCELLED.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},   {WriteScript::Wake7}, {WriteScript::Version},
        {WriteScript::Ka},      {WriteScript::Uid},   {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    AcGateState gate;
    gate.deny = true;
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    opt.ac_gate = &AcGateState::fn;
    opt.ac_gate_ctx = &gate;
    opt.ac_gate_wait_ms = 1000;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_CANCELLED, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, gate.calls);
  }
  {
    // WAIT until the configured deadline: AC skipped as CANCELLED.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::Wake7},   {WriteScript::Wake7}, {WriteScript::Version},
        {WriteScript::Ka},      {WriteScript::Uid},   {WriteScript::Pwd},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
    };
    install_lock_reports(script, 0x0f);
    start_legacy_script(b, script);
    AcGateState gate;
    gate.wait_forever = true;
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    opt.ac_gate = &AcGateState::fn;
    opt.ac_gate_ctx = &gate;
    opt.ac_gate_wait_ms = 300;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_CANCELLED, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(8, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_TRUE(gate.calls >= 2);
    TEST_ASSERT_TRUE(b.result_at - script.at[7] >= 290);
  }
  {
    // DK: gate ALLOW sends AC_ON after verification.
    Bench b;
    WriteScript script;
    script.steps = {
        {WriteScript::DkWake},  {WriteScript::D6},   {WriteScript::D8},
        {WriteScript::Control, BYD_CMD_UNLOCK},
        {WriteScript::Subscribe},
        {WriteScript::Control, BYD_CMD_AC_ON},
    };
    install_lock_reports(script, 0x0f);
    start_dk_script(b, script);
    AcGateState gate;
    byd_unlock_options_t opt = {};
    opt.ac_after = true;
    opt.ac_gate = &AcGateState::fn;
    opt.ac_gate_ctx = &gate;
    opt.ac_gate_wait_ms = 1000;
    TEST_ASSERT_EQUAL_INT(BYD_ACCEPT_ACCEPTED, static_cast<int>(byd_controller_unlock(&b.ctl, &opt)));
    TEST_ASSERT_TRUE(run(b, 30000));
    assert_result(b, BYD_RESULT_OK, BYD_REASON_STATUS_CONFIRMED);
    TEST_ASSERT_TRUE(b.last.ac_attempted);
    TEST_ASSERT_EQUAL_INT(BYD_RESULT_OK, static_cast<int>(b.last.ac_result));
    TEST_ASSERT_EQUAL_INT(6, static_cast<int>(b.link.write_calls.size()));
    TEST_ASSERT_EQUAL_INT(1, gate.calls);
  }
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_legacy_unlock_end_to_end);
  RUN_TEST(test_legacy_version_validation);
  RUN_TEST(test_legacy_ka_validation);
  RUN_TEST(test_legacy_auth_outcomes);
  RUN_TEST(test_legacy_early_e2_before_pwd_ignored);
  RUN_TEST(test_legacy_stale_ack_ignored);
  RUN_TEST(test_legacy_late_ack_after_deadline_ignored);
  RUN_TEST(test_legacy_wrong_cmd_ack_then_timeout);
  RUN_TEST(test_legacy_ack_rejected);
  RUN_TEST(test_legacy_control_write_outcomes);
  RUN_TEST(test_legacy_link_failures);
  RUN_TEST(test_legacy_tx_gate_denied);
  RUN_TEST(test_dk_unlock_end_to_end);
  RUN_TEST(test_dk_d6_failures);
  RUN_TEST(test_dk_d8_failures);
  RUN_TEST(test_dk_random_unavailable);
  RUN_TEST(test_dk_write_and_ack_outcomes);
  RUN_TEST(test_dk_tx_gate_denied);
  RUN_TEST(test_key_validation_and_accept_rules);
  RUN_TEST(test_family_selection_and_preference);
  RUN_TEST(test_queue_full_and_cancel_before_start);
  RUN_TEST(test_cancel_during_auth_stops_before_control);
  RUN_TEST(test_cancel_after_tx_ignored);
  RUN_TEST(test_sequential_queue_order);
  RUN_TEST(test_callbacks_cancel_and_resubmit);
  RUN_TEST(test_poll_reentrancy_guard);
  RUN_TEST(test_cleared_keys_path_does_not_touch_link);
  RUN_TEST(test_legacy_lock_verify_confirmed);
  RUN_TEST(test_legacy_lock_verify_mismatch_and_ack_only);
  RUN_TEST(test_legacy_verify_reports_before_ack_ignored);
  RUN_TEST(test_legacy_verify_subscribe_waits_for_slow_ack);
  RUN_TEST(test_dk_lock_verify_confirmed_and_mismatch);
  RUN_TEST(test_read_only_confirmed_legacy_and_dk);
  RUN_TEST(test_read_only_timeout_and_clamp);
  RUN_TEST(test_read_only_queued_behind_command);
  RUN_TEST(test_legacy_composite_lock_sequence);
  RUN_TEST(test_legacy_composite_post_skip);
  RUN_TEST(test_legacy_unlock_ac_after);
  RUN_TEST(test_legacy_retry_rules);
  RUN_TEST(test_dk_composite_and_ac_after);
  RUN_TEST(test_dk_rebuild_and_budget);
  RUN_TEST(test_gatt_cache_legacy);
  RUN_TEST(test_gatt_cache_dk);
  RUN_TEST(test_legacy_lock_41_retry_success);
  RUN_TEST(test_legacy_lock_41_retry_skipped);
  RUN_TEST(test_dk_lock_41_retry_success);
  RUN_TEST(test_lock_step_ms_timing_and_validation);
  RUN_TEST(test_unlock_ac_gate);
  RUN_TEST(test_fuzz_random_sequences_converge);
  return UNITY_END();
}
