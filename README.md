# BydControl

面向 Arduino-ESP32 4.0.0 的 BYD 车辆 BLE 控车 Arduino 库（非官方）。提供 Legacy（老钥匙）与 DK（新钥匙）两套协议的统一 C++ 接口，通过非阻塞状态机执行解锁、锁车、开空调、开后备箱、下电、关窗与只读锁态请求。

- 许可：MIT + NO CLAUDE License（MITNC-1.0），见 [LICENSE](LICENSE)

## 功能

- Legacy 与 DK 钥匙统一接口，可在运行时选择或固定钥匙家族。
- 非阻塞入队 + `poll()` 驱动：入队立即返回，结果通过回调或读取接口获取。
- 支持解锁、锁车、开空调、开后备箱、下电、关窗与只读锁态请求。
- 锁车复合序列（可选下电 → 锁车 → 锁态核验 → 可选关窗），步骤间隔可配置（`lock_step_ms`）。
- 解锁联动开空调；解锁与锁车均支持发送前门控。
- 锁态核验：回执之后根据车端锁态上报判断 `MATCH` / `OPPOSITE` / `UNVERIFIED`。
- 锁车 `0x41` 拒绝重试：核验确认仍未锁定且无矛盾上报后，等待至少 1 秒在同一连接重试锁车一次。
- 内置 ESP32 BLE 适配器 `BydEsp32BleLink`，无需外部接线；也支持自定义 `BydLink` 传输。
- 发送门控 `BydTxGate`、宿主 GATT 缓存钩子 `BydGattCache`。
- 密钥与会话上下文支持安全擦除（`clearKeys()`、`end()`、析构）。

## 环境要求

- Arduino-ESP32 **4.0.0** 或更新版本（使用内置 `BLE.h`，ESP-IDF 6.1.1 / Mbed TLS 4）。
- 带 BLE 的 ESP32 系列开发板；当前在 ESP32-C3 上验证。

## 安装

Arduino IDE：

1. 安装 Arduino-ESP32 4.0.0 开发板支持。
2. 将本目录 `BydControl` 放入 Arduino `libraries` 目录，或打包为 ZIP 后通过“项目 → 加载库 → 添加 .ZIP 库”安装。
3. 打开“文件 → 示例 → BydControl”，替换示例中的占位密钥后编译烧录。

PlatformIO（`platformio.ini`）：

```ini
[env:esp32c3]
platform = espressif32@9.0.0
board = esp32-c3-devkitm-1
framework = arduino
lib_deps = https://github.com/QiYueYiya/BydControl.git#v1.0.0
```

示例位于 `examples/<名称>/<名称>.ino`。库只使用板载 BLE，不需要任何外部接线。串口监视器设为 115200 波特率查看示例输出。BLE 天线区域避免被金属遮挡。

## 快速上手

```cpp
#include <Arduino.h>
#include <string.h>
#include <BydControl.h>
#include <port/BydEsp32BleLink.h>

BydEsp32BleLink bleLink;
BydControl byd(bleLink);

static void onResult(const BydResultInfo& info, void* ctx)
{
  (void)ctx;
  Serial.printf("command=0x%02X result=%d reason=%d reject=%u verdict=%d lock=%d elapsed=%lu ms\n",
                info.command, (int)info.result, (int)info.reason,
                (unsigned)info.reject_code, (int)info.verdict,
                (int)info.lock_state, (unsigned long)info.elapsed_ms);
}

static void onProgress(const BydProgress& p, void* ctx)
{
  (void)ctx;
  Serial.printf("stage=%d elapsed=%lu ms\n", (int)p.stage, (unsigned long)p.elapsed_ms);
}

void setup()
{
  Serial.begin(115200);
  delay(200);

  // 占位密钥：替换为真实值，不要提交到代码仓库
  BydLegacyKey key = {};
  const uint8_t mac[BYD_MAC_LEN] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
  memcpy(key.mac, mac, sizeof(mac));      // 显示序
  key.addr_type = 0;                      // 0 公共 / 1 随机
  memcpy(key.uid, "00000000001", BYD_LEGACY_UID_LEN);
  if (!bydLegacyKeySetPwd(key, "0000000000000000000000000001")) return;  // 28 位十六进制密码
  if (!byd.setLegacyKey(key)) return;

  BydCallbacks cb;
  cb.onResult = onResult;
  cb.onProgress = onProgress;
  if (!byd.begin(cb)) return;             // 初始化 BLE 与适配器

  BydUnlockOptions opt = {};              // opt.ac_after = true 可联动开空调
  BydAccept accept = byd.unlock(opt);     // 仅入队，立即返回
  Serial.printf("accept=%d\n", (int)accept);
}

void loop()
{
  byd.poll();                             // 非阻塞；建议每 5–20 ms 调用一次
  delay(10);
}
```

## 使用指南

### 生命周期与调用顺序

1. 构造 `BydEsp32BleLink`（全局对象）并传给 `BydControl`。
2. 在 `begin()` 前或之后注入密钥：`setLegacyKey()` / `setDkKey()`。
3. 配置可选能力：`setPreferredFamily()`、`setTxGate()`、`setGattCache()`。
4. 调用 `begin(callbacks)`；成功后所有回调在 `poll()` 内触发。
5. 在任意位置调用 `unlock()` / `lock()` 等入队指令，入队立即返回 `BydAccept`。
6. 在 `loop()` 中持续调用 `poll()`；任务按入队顺序串行执行。
7. 完成后用 `onResult` 或 `takeResult()` 获取结果，用 `onLockState` 或 `lastLockState()` 获取锁态结论。
8. 不再使用时调用 `end()`；`end()` 会清空密钥、结果与内部状态，需要重新注入密钥后才能再次使用。

`begin()` 必须在 `poll()` 之前成功调用一次。`end()` 后可再次 `begin()`，但密钥已被擦除，需重新设置。`poll()` 单次不阻塞、不延时；仅在已 `begin()` 时生效。

### 密钥配置

Legacy 密钥（`BydLegacyKey`）：

- `mac[6]`：车机 BLE MAC，显示序（`mac[0]` 是 `AA:BB:CC:DD:EE:FF` 的第一个字节），不能全 `0x00` 或全 `0xFF`。
- `addr_type`：`0` 公共地址，`1` 随机地址，其他值无效。
- `uid[11]`：11 个 ASCII 数字字符，不能全为 `'0'`。
- `pwd[BYD_LEGACY_PWD_HEX_LEN + 1]`：蓝牙密码，28 个十六进制字符（大小写均可）+ 结尾 `\0`，库内部解析为协议使用的 14 字节；解码后的 14 字节不能全为 0。可以直接用 `bydLegacyKeySetPwd(key, "28 位十六进制字符串")` 写入并做格式检查，也可以自行 `memcpy` 28 个字符并保证 `pwd[28] = '\0'`。

DK 密钥（`BydDkKey`）：

- `mac[6]`、`addr_type` 规则同上。
- `key_slot`：钥匙槽位。
- `dk[32]` 与 `dk_len`：`dk_len` 取 `1..32`，`dk[0..dk_len-1]` 不能全为 0。

校验失败时 `setLegacyKey()` / `setDkKey()` 返回 `false`，原有密钥保持不变。

钥匙家族选择：

- `setPreferredFamily(BYD_KEY_LEGACY)` 或 `setPreferredFamily(BYD_KEY_DK)` 固定使用某种钥匙；若所选钥匙未配置，入队返回 `BYD_ACCEPT_NOT_CONFIGURED`。
- 默认 `BYD_KEY_NONE`：两种都配置时优先 DK，否则使用已配置的一种。
- 两者都未配置时，任何指令入队返回 `BYD_ACCEPT_NOT_CONFIGURED`。

安全规则：

- 宿主需要保存密钥时请使用加密存储；库不在 Flash/文件/NVS 写入密钥。
- `clearKeys()`、`end()` 与析构会擦除内存中的密钥与会话数据。
- 不要把真实 MAC/UID/PWD/DK 提交到代码仓库或打印到日志。
- `onData` 转发的只是链路层收到的原始通知密文分片；库本身不会输出密钥。

### 入队指令

所有指令只负责入队，返回 `BydAccept`：

- `unlock(opt)`：解锁 `0x05`。`opt.ac_after = true` 时，解锁成功后在同一连接追加 `AC_ON`（`0x03`），结果写入 `ac_attempted` / `ac_result`，不改变解锁主结果。
  - `opt.ac_gate` / `opt.ac_gate_ctx` / `opt.ac_gate_wait_ms`：可选发送前门控（`BYD_AC_GATE_ALLOW` / `DENY` / `WAIT`）；核验完成后若门控返回 `WAIT`，会话持续轮询直到 `ac_gate_wait_ms` 或任务余量耗尽；`DENY`/超时跳过空调并令 `ac_attempted=true`、`ac_result=CANCELLED`，主解锁结果不变。默认 `ac_gate = NULL` 时立即发送。
- `lock(opt)`：锁车 `0x07`。
  - `opt.power_off = true`：先发下电（PRE），默认 `0x08`，可用 `opt.power_cmd = BYD_CMD_POWER_OFF_ALT`（`0x09`）切换。
  - `opt.close_windows = true`：锁车核验后发关窗（POST），默认 `0x0C`，可用 `opt.window_cmd = BYD_CMD_CLOSE_WINDOWS_ALT`（`0x0B`）切换。
  - `power_cmd` / `window_cmd` 非 0 时必须是对应的合法指令，即使对应布尔开关为 `false` 也会被校验；非法值返回 `BYD_ACCEPT_INVALID_ARG`。
  - `opt.lock_step_ms`：复合序列步骤间隔（`0..3000`，默认库常量 `1000`，`0` 表示不额外等待）；超出 `3000` 返回 `BYD_ACCEPT_INVALID_ARG`。仅对带 `power_off` / `close_windows` 的锁车序列生效。
  - `opt.retry_lock_41 = true`：适用于自动/BOOT 场景的锁车。锁车回执拒绝码为 `0x41` 时，在同一条已认证连接上读取锁态；确认稳定未锁定且期间没有非解锁上报，等待 `max(lock_step_ms, 1000)` 毫秒后复查仍满足条件，再重试锁车一次。重试不重放下电（PRE），成功且锁态确认后仍按配置执行关窗（POST）；复核失败、断链或超时以原始 `REJECTED` + `ACK_REJECTED` + `reject_code=0x41` 结束。手动锁车与解锁不启用该重试。
- `acOn()`（`0x03`）、`openTrunk()`（`0x06`）、`powerOff()`（`0x08`）、`closeWindows()`（`0x0C`）：单指令快捷方法。
- `requestLockState(timeout_ms)`：只读锁态，不发送任何控车帧；`timeout_ms = 0` 使用默认 `6000 ms`，非 0 时裁剪到 `1000..15000 ms`。

队列与并发：

- 请求队列深度 `BYD_QUEUE_DEPTH = 4`；当前任务正在执行时仍可继续入队，最多再排 4 个待执行请求。
- 队列已满返回 `BYD_ACCEPT_QUEUE_FULL`；同一时刻只有一个任务占用链路。
- 入队不会因控制器忙而拒绝；单任务串行执行。
- 所有 `BydControl` 方法应在同一任务（通常为 Arduino `loop` 或单个宿主任务）中调用，不要多任务并发访问同一实例。

### 回调与结果读取

`BydCallbacks` 中所有函数指针均可为空，`ctx` 会原样传给每个回调。回调都在 `poll()` 调用栈内执行，禁止在回调中阻塞或再次调用 `poll()`；可以调用 `cancel()`、`state()`、`busy()` 等。

- `onProgress(const BydProgress& p, void* ctx)`：阶段变化时触发，`p.stage` 为当前阶段，`p.elapsed_ms` 为任务开始至今的耗时；同一阶段不重复触发。任务结束时会先收到 `BYD_STAGE_DONE`。
- `onResult(const BydResultInfo& info, void* ctx)`：每个任务最终结束时触发一次，包括失败、取消、拒绝与超时；若该任务产生锁态结论，`onResult` 先于 `onLockState`。
- `onLockState(const BydLockStateInfo& info, void* ctx)`：锁车/解锁核验或只读锁态请求产生锁态结论时触发，并与 `lastLockState()` 同步更新。
- `onData(const uint8_t* data, size_t len, void* ctx)`：收到链路上报的原始通知密文分片时触发；`data` 只在回调期间有效，如需保留请自行复制。

结果读取：

- 每个任务结束时最近一次结果会保存在控制器中；`onResult` 触发不会清除它。
- `takeResult(&out)` 取走最近一次结果并返回 `true`，取走后再次调用返回 `false`；后续任务完成后会再次变为可取。
- `clearResult()` 直接丢弃当前保存的结果。
- `lastLockState(&out)` 读取最近一次锁态结论，不消费（可重复读取）。
- 使用 `onData` 时 `poll()` 每次最多处理 32 个链路事件与 32 个通知分片，积压较多时会分散到多次 `poll()`。

示例：

```cpp
static void onResult(const BydResultInfo& r, void* ctx)
{
  auto* byd = static_cast<BydControl*>(ctx);
  if (r.result == BYD_RESULT_OK && r.reason == BYD_REASON_STATUS_MISMATCH) {
    // 车端回执成功，但锁态核验结果与预期相反
  }
  BydLockStateInfo lock;
  if (byd->lastLockState(&lock)) {
    Serial.printf("stable=%d state=%d reports=%u ignored=%u\n",
                  lock.stable, (int)lock.state,
                  (unsigned)lock.reports, (unsigned)lock.ignored);
  }
}

BydCallbacks cb;
cb.ctx = &byd;
cb.onResult = onResult;
```

### 取消、状态与发送门控

- `cancel()`：清空尚未开始的排队请求；若有当前任务，则在下次 `poll()` 生效。发送前取消会以 `BYD_RESULT_CANCELLED` / `BYD_REASON_CANCELLED` 结束；若主控制帧已经提交（进入发送或等待回执），主结果不受影响，仅跳过尚未执行的 POST 步骤；若 PRE 已发、序列等待中取消，则以取消结束且不再发送主步骤。
- `busy()`：当前是否有任务正在执行或排队。
- `state()`：当前状态，见 `BydState` 枚举。
- `setTxGate(gate, ctx)`：`gate(cmd, ctx)` 在每条控制帧构造前调用，返回 `false` 表示拒绝发送该帧。主步骤或 PRE 下电被拒会以 `BYD_RESULT_CANCELLED` / `BYD_REASON_HOOK_DENIED` 结束；后置步骤（关窗、联动空调）被拒只跳过该步，不改变锁车/解锁主结果（联动空调记为 `ac_result = CANCELLED`）。鉴权帧不受门控。
- 传入空指针 `setTxGate(nullptr)` 清除门控。

### 锁态核验与只读锁态

- 锁车与解锁的 PRIMARY 控制帧收到有效回执后进入锁态核验：先订阅锁态上报，再在核验窗口内判断是否出现稳定观测。
- 控制回执之前收到的锁态上报不用于本次核验。
- 核验是否成功与主结果分开表达：主结果 `result` 表示控制指令是否被车端接受，`verdict` 与 `reason` 表示锁态是否符合预期。`result == BYD_RESULT_OK` 且 `reason == BYD_REASON_STATUS_MISMATCH` 时，说明车端回了成功回执，但核验到的锁态与预期相反，后续的关窗/联动空调也会被跳过。
- 仅收到单条上报或未形成稳定观测时，结论为 `BYD_VERDICT_UNVERIFIED` / `BYD_REASON_ACK_ONLY`，`lock_state` 可能是 `UNKNOWN`，不能当作锁态已确认。
- `requestLockState(timeout_ms)` 为只读任务：不发送控制帧。若连接、鉴权、订阅等前置步骤成功，任务结果为 `BYD_RESULT_OK`，锁态形成稳定观测时 `reason = BYD_REASON_STATUS_CONFIRMED`、`lock_state` 为 `LOCKED`/`UNLOCKED`；未形成稳定观测时 `reason = BYD_REASON_ACK_ONLY`、`lock_state` 可能为 `UNKNOWN`。前置步骤失败时返回对应失败结果与原因。

### 自定义链路与 GATT 缓存

继承 `BydLink` 可接入其他 BLE 实现：

- `bool begin()` / `void end()`：初始化与释放链路资源。
- `requestConnect(mac, addr_type, deadline_ms)`、`requestDiscover(profile, deadline_ms)`、`requestSubscribe(cccd_handle, deadline_ms)`、`requestWrite(tx_handle, data, len, deadline_ms)`、`requestDisconnect(deadline_ms)`：均由 `poll()` 调用，必须立即返回，不得阻塞；完成后通过事件/通知队列返回结果。`mac` 为显示序，`deadline_ms` 是库时钟上的绝对毫秒时间戳。
- `bool pollEvent(BydLinkEvent* out)`：非阻塞取出一个链路事件。
- `bool pollNotification(uint8_t* buf, size_t cap, size_t* len)`：非阻塞取出一个原始通知分片；缓冲区不足或暂无数据时返回 `false`（分片应保留不出队）。
- `bool linkUp() const`：当前是否已连接。

`BydLinkEvent` 事件类型为 `LinkUp`、`LinkDown`、`Discovered`（填写 `tx_handle`/`rx_handle`/`cccd_handle` 与 `conn`）、`Subscribed`、`WriteDone`、`Error`。`status` 取 `BYD_LINK_OK`（0）、`BYD_LINK_ERR_FAILED`（-1）、`BYD_LINK_ERR_TIMEOUT`（-2）、`BYD_LINK_ERR_NOT_CONNECTED`（-3）、`BYD_LINK_ERR_NOT_FOUND`（-4）、`BYD_LINK_ERR_BUSY`（-5）、`BYD_LINK_ERR_CANCELLED`（-6）、`BYD_LINK_ERR_BTSTACK`（-7）。`at_ms` 为到达时间戳，填 0 时库在轮询到事件时补当前时间。`WriteDone` 若写入超时或结果不明，必须将 `may_have_sent` 置 `true`，库不会自动重发这种写入。

`BydGattProfile` 包含 128 位 `service_uuid`、可选回退 `fallback_service`（`has_fallback` 为真时使用，通常为 `0x3008`）、`tx_uuid` 与 `rx_uuid`，UUID 数组均为标准大端顺序。

`BydGattCache` 为可选宿主缓存：

- `load(key, out)`：命中时返回 `true` 并填充 `tx_handle`/`rx_handle`/`cccd_handle`，命中后跳过服务发现。
- `store(key, handles)`：鉴权成功后保存句柄。
- `invalidate(key)`：缓存失效时清除。

`BydGattKey` 包含 `family`、`addr_type` 与显示序 `mac[6]`。内置 `BydEsp32BleLink` 每次会话执行完整服务发现；GATT 缓存命中由自定义 `BydLink` 使用，使用 `BydEsp32BleLink` 时无需调用 `setGattCache()`。

### 使用 BydEsp32BleLink

通常只需把它传给 `BydControl` 并依赖 `BydControl::begin()` / `end()`：

- 同一时间使用一个 `BydEsp32BleLink` 实例。
- `begin()` 时若 BLE 尚未初始化，会调用 `BLE.begin("BydControl")` 并托管 BLE，`end()` 时调用 `BLE.end(false)`；若应用已自行初始化 BLE，适配器复用且不会在 `end()` 中关闭它。
- `begin()` 失败后可以重试；`end()` 会停止通信任务、断开连接并复位适配器状态。
- 适配器不持有密钥、不解析协议帧；所有超时与业务状态由 `BydControl::poll()` 驱动。底层 BLE 调用的超时由协议栈自身处理；库侧截止时间到达后按超时结束任务。

编译期配置（可通过 `platformio.ini` 的 `build_flags` 或 Arduino 编译选项覆盖）：

- `BYD_CONTROL_ENABLE_ESP32_BLE`：默认 `1`；设为 `0` 时不编译适配器，适合只用自定义链路的场景。
- `BYD_ESP32_TASK_STACK`：通信任务栈大小，默认 `4096` 字节。
- `BYD_ESP32_TASK_PRIORITY`：通信任务优先级，默认 `1`。
- `BYD_ESP32_TASK_CORE`：通信任务绑定的核心，默认 `0`。
- `BYD_ESP32_CMD_DEPTH`：适配器命令队列深度，默认 `8`。

## API 参考

头文件：`#include <BydControl.h>`（核心 API）与 `#include <port/BydEsp32BleLink.h>`（ESP32 适配器）。公开 C++ 类型是稳定 C 类型的别名，例如 `BydResultInfo` 即 `byd_result_info_t`。

### BydControl

构造函数与生命周期：

- `explicit BydControl(BydLink& link)`：绑定链路；对象不可拷贝、不可移动。
- `bool begin(const BydCallbacks& callbacks = BydCallbacks())`：保存回调并启动链路。已启动时再次调用直接返回 `true`；启动失败返回 `false`，可重试。
- `void end()`：结束当前任务与链路，清空队列、密钥、结果与最近锁态；之后可再次 `begin()`。
- `void poll()`：推进控制状态机；未 `begin()` 时为空操作。不可在回调中调用。

密钥与配置：

- `bool setLegacyKey(const BydLegacyKey& key)`
- `bool bydLegacyKeySetPwd(BydLegacyKey& key, const char* hex)`：把恰好 28 个十六进制字符写入 `key.pwd` 并补 `\0`；长度或字符非法时返回 `false`，`key.pwd` 不变。
- `bool setDkKey(const BydDkKey& key)`
- `void clearKeys()`
- `void setPreferredFamily(BydKeyFamily family)`
- `void setGattCache(BydGattCache* cache)`（传 `nullptr` 关闭）
- `void setTxGate(BydTxGate gate, void* ctx = nullptr)`

指令（返回 `BydAccept`）：

- `BydAccept unlock(const BydUnlockOptions& opt = {})`
- `BydAccept lock(const BydLockOptions& opt = {})`
- `BydAccept acOn()`
- `BydAccept openTrunk()`
- `BydAccept powerOff()`
- `BydAccept closeWindows()`
- `BydAccept requestLockState(uint32_t timeout_ms = BYD_LOCK_READ_DEFAULT_MS)`

状态与结果：

- `void cancel()`
- `bool busy() const`
- `BydState state() const`
- `void clearResult()`
- `bool takeResult(BydResultInfo* out)`
- `bool lastLockState(BydLockStateInfo* out)`

### 数据结构

- `BydUnlockOptions`：`bool ac_after`、`byd_ac_gate_fn ac_gate`、`void *ac_gate_ctx`、`uint32_t ac_gate_wait_ms`。
- `BydLockOptions`：`bool power_off`、`bool close_windows`、`uint8_t power_cmd`、`uint8_t window_cmd`、`uint16_t lock_step_ms`、`bool retry_lock_41`。
- `BydResultInfo`：
  - `uint8_t command`：主指令；只读锁态任务为 `0`。
  - `BydResult result`、`BydReason reason`、`uint8_t reject_code`。
  - `uint32_t elapsed_ms`：自任务开始到结束的耗时（重试期间不重置）。
  - `BydLockVerdict verdict`、`BydLockState lock_state`。
  - `bool ac_attempted`、`BydResult ac_result`：仅在 `ac_attempted` 为 `true` 时有意义。
  - `bool cached`：是否命中 GATT 缓存。
- `BydLockStateInfo`：`state`、`valid`（是否形成有效稳定观测）、`stable`、`reason`、`elapsed_ms`、`reports`（有效上报数）、`ignored`（被忽略的上报数）。
- `BydProgress`：`stage`、`elapsed_ms`。
- `BydGattHandles`：`tx_handle`、`rx_handle`、`cccd_handle`。
- `BydGattKey`：`family`、`addr_type`、`mac[6]`。

### 枚举与常量

`BydKeyFamily`：`BYD_KEY_NONE = 0`、`BYD_KEY_LEGACY = 1`、`BYD_KEY_DK = 2`。

指令常量：`BYD_CMD_AC_ON = 0x03`、`BYD_CMD_UNLOCK = 0x05`、`BYD_CMD_LOCK = 0x07`、`BYD_CMD_POWER_OFF = 0x08`、`BYD_CMD_POWER_OFF_ALT = 0x09`、`BYD_CMD_CLOSE_WINDOWS_ALT = 0x0B`、`BYD_CMD_CLOSE_WINDOWS = 0x0C`。

`BydAccept`：`BYD_ACCEPT_ACCEPTED = 0`、`BYD_ACCEPT_QUEUE_FULL = 2`、`BYD_ACCEPT_INVALID_ARG = 3`、`BYD_ACCEPT_NOT_CONFIGURED = 4`。

`BydResult`：`BYD_RESULT_OK = 0`、`BYD_RESULT_FAIL_BEFORE_TX = 1`、`BYD_RESULT_TX_NO_ACK = 2`、`BYD_RESULT_REJECTED = 3`、`BYD_RESULT_AUTH_REJECTED = 4`、`BYD_RESULT_CANCELLED = 5`。

含义：

- `OK`：收到车端匹配的回执且状态为成功。注意还需结合 `reason` / `verdict` 判断锁态核验是否一致。
- `FAIL_BEFORE_TX`：控制帧未提交到协议栈，可安全重试。
- `TX_NO_ACK`：控制帧可能已发出但未收到有效回执，库不会自动重发。
- `REJECTED`：车端拒绝指令，`reject_code` 为拒绝码。
- `AUTH_REJECTED`：鉴权被车端拒绝。
- `CANCELLED`：发送前被取消，或被 `BydTxGate` 拒绝。

`BydReason`（括号内为数值）：

- 通用：`BYD_REASON_NONE` (0)
- 配置/入队/门控：`INVALID_ACTION` (1)、`INVALID_KEY` (2)、`NOT_CONFIGURED` (3)、`QUEUE_FULL` (4)、`BUSY` (5)、`RADIO_BUSY` (6)、`HOOK_DENIED` (26)、`CANCELLED` (27)
- 链路：`CONNECT_FAILED` (7)、`CONNECT_TIMEOUT` (8)、`DISCOVER_FAILED` (9)、`SUBSCRIBE_FAILED` (10)、`LINK_UNAVAILABLE` (11)、`DISCONNECT_TIMEOUT` (12)
- 鉴权：`VERSION_INVALID` (13)、`KA_INVALID` (14)、`SEED_INVALID` (15)、`AUTH_WRITE_FAILED` (16)、`AUTH_TIMEOUT` (17)、`AUTH_REJECTED` (18)
- 发送/回执：`WRITE_FAILED` (19)、`NO_ACK` (20)、`ACK_REJECTED` (21)、`ACK_TIMEOUT` (22)
- 锁态：`STATUS_CONFIRMED` (23)、`STATUS_MISMATCH` (24)、`ACK_ONLY` (25)
- 其他：`INVALID_FRAME` (28)、`UNKNOWN` (29)

完整枚举定义在 `src/byd_types.h`。

`BydLockState`：`BYD_LOCK_UNKNOWN = 0`、`BYD_LOCK_UNLOCKED = 1`、`BYD_LOCK_LOCKED = 2`。

`BydLockVerdict`：`BYD_VERDICT_UNVERIFIED = 0`、`BYD_VERDICT_MATCH = 1`、`BYD_VERDICT_OPPOSITE = 2`。

`BydState`：`BYD_STATE_IDLE = 0`、`BYD_STATE_CONNECTING = 1`、`BYD_STATE_DISCOVERING = 2`、`BYD_STATE_SUBSCRIBING = 3`、`BYD_STATE_AUTHENTICATING = 4`、`BYD_STATE_SENDING = 5`、`BYD_STATE_WAITING_ACK = 6`、`BYD_STATE_VERIFYING_LOCK = 7`、`BYD_STATE_SEQUENCE_WAIT = 8`、`BYD_STATE_RETRY_BACKOFF = 9`、`BYD_STATE_CLOSING = 10`。

`BydStage`：`BYD_STAGE_IDLE = 0`、`BYD_STAGE_CONNECT = 1`、`BYD_STAGE_DISCOVER = 2`、`BYD_STAGE_SUBSCRIBE = 3`、`BYD_STAGE_AUTH = 4`、`BYD_STAGE_SEND = 5`、`BYD_STAGE_WAIT_ACK = 6`、`BYD_STAGE_VERIFY = 7`、`BYD_STAGE_SEQUENCE_WAIT = 8`、`BYD_STAGE_RETRY_BACKOFF = 9`、`BYD_STAGE_CLOSE = 10`、`BYD_STAGE_DONE = 11`。

常用常量：

- 尺寸：`BYD_MAC_LEN = 6`、`BYD_LEGACY_UID_LEN = 11`、`BYD_LEGACY_PWD_HEX_LEN = 28`（密码十六进制字符数）、`BYD_LEGACY_PWD_LEN = 14`（解码后的协议字节数）、`BYD_DK_MAX_LEN = 32`、`BYD_FRAME_LEN = 20`。
- 队列与事件：`BYD_QUEUE_DEPTH = 4`、`BYD_LINK_EVENT_DEPTH = 8`、`BYD_NOTIFY_SLOTS = 8`、`BYD_NOTIFY_SLOT_LEN = 64`。
- 其余时序常量位于 `src/byd_config.h`，可在编译时覆盖。

## 时序与行为约定

默认时序（毫秒）：

- 单任务总预算 `BYD_SESSION_MS = 15000`；收尾预留 `BYD_CLOSE_RESERVE_MS = 250`、收尾上限 `BYD_CLOSE_MAX_MS = 2400`。
- 连接 `BYD_CONNECT_MS = 6000`、发现 `BYD_DISCOVER_MS = 6000`、回复窗口 `BYD_REPLY_MS = 2500`、单次写截止 `BYD_HOST_WRITE_MS = 250`。
- Legacy：`2` 次唤醒间隔 `200`，步骤间隔 `60`，收尾保护 `40`。
- DK：唤醒间隔 `200`，鉴权间隔 `180`，D6/D8 超时各 `5000`，控制回执超时 `3000`。
- 锁态核验：上报新鲜度 `5000`，稳定间隔 `100`，配对上限 `1600`，核验窗口 `3200`，订阅延迟 `65`，鉴权后门槛 `800`；只读锁态默认 `6000`，范围 `1000..15000`。
- 复合序列与重试：步骤间隔由 `BydLockOptions.lock_step_ms` 提供（常量默认 `1000`，范围 `0..3000`，步进建议 `100`）；Legacy 最多重试 `1` 次、退避 `250`、最小剩余预算 `4000`；`0x41` 锁车重试最小等待 `1000`。

行为约定：

- **发送后不自动重发**：写结果可能已提交（`may_have_sent`）时，结果归为 `TX_NO_ACK`，库不会自动再发同一控制帧。只有 `FAIL_BEFORE_TX` 且满足条件才可能重试。
- **Legacy 重试**：仅对单指令、非复合序列任务，最多重试一次。鉴权失败、`WRITE_FAILED`、`TX_NO_ACK`、复合序列不重试，被取消也不重试。
- **复合序列**：锁车为 PRE（可选下电）→ `lock_step_ms` → PRIMARY（锁车）→ 锁态核验 → `lock_step_ms` → POST（可选关窗）；主结果只取锁车步骤。主步骤被拒/失败、锁态 `STATUS_MISMATCH`、取消、断链或预算不足时跳过 POST。
- **锁车 `0x41` 重试**：`retry_lock_41 = true` 且主步骤为锁车、回执 `status = 0x41` 时，在原连接继续监听 15 字节锁态上报；出现稳定未锁定观测后安排在 `max(lock_step_ms, 1000)` 后复查。期间出现任何非解锁上报（锁定/未知）、断链、取消、预算不足或复查非未锁定，都会放弃重试并以上述原始拒绝结束；只重试一次，重试结果（含再次拒绝、`TX_NO_ACK`）作为最终结果。重试成功且锁态确认时继续执行 POST 关窗。
- **解锁联动空调**：`ac_after = true` 且解锁成功、锁态未矛盾、未取消、预算足够时，在同一连接追加 `AC_ON`，结果写入 `ac_attempted` / `ac_result`；设置 `ac_gate` 时先轮询门控（最多 `ac_gate_wait_ms`），`DENY` 或超时记为 `CANCELLED` 并跳过。
- **取消**：见“取消、状态与发送门控”。
- **耗时**：`elapsed_ms` 从任务第一次开始计时；Legacy 重试退避期间不重置。

## 资源占用

在 ESP32-C3（Arduino-ESP32 4.0.0，`-Wall -Wextra`）上的参考值：

- `BydControl` 实例约 2 KB（2096 字节，含控制器上下文、回调与缓存钩子）。
- `BydEsp32BleLink` 实例约 6.3 KB（6256 字节，含 4096 字节任务栈与静态队列存储）。
- 示例整体（含 BLE 协议栈与 Arduino 核心）：RAM 约 27 KB（8.3%，27,160 字节），Flash 约 707 KB（53.9%）。

核心库不使用 `malloc`/`new`/`String`/STL 容器；适配器任务、队列与栈均为静态分配。具体数值随工具链、芯片型号与编译选项变化。

## 示例

`examples/` 下四个示例均使用占位密钥，烧录前必须替换：

- `Unlock`：Legacy 解锁，演示 `onResult`、`onProgress` 与 `BydUnlockOptions`。
- `LockWithSequence`：Legacy 下电 + 锁车 + 关窗复合序列，演示 `BydLockOptions`。
- `LockStateRead`：只读锁态请求，演示 `onLockState`、`lastLockState()` 与锁态文本映射。
- `DkKey`：DK 解锁，演示 `BydDkKey` 与 `setDkKey()`。

所有示例的 `loop()` 只调用 `byd.poll()` 并 `delay(10)`；需要更细的时序粒度时可改为 `delay(5)`。

## 常见问题

- **`begin()` 返回 `false`**：BLE 初始化或适配器启动失败；检查是否重复初始化、是否同时激活了多个适配器、开发板是否支持 BLE，可重试。
- **入队返回 `BYD_ACCEPT_NOT_CONFIGURED`**：没有可用密钥，或 `setPreferredFamily()` 指定的家族未配置。检查密钥是否先于入队设置，以及 `addr_type`/UID/PWD/DK 是否通过校验。
- **入队返回 `BYD_ACCEPT_QUEUE_FULL`**：已有 4 个待执行请求；继续 `poll()` 等待完成，或 `cancel()` 清空队列。
- **回调不触发**：确认 `begin()` 成功、`loop()` 持续调用 `poll()`，且没有在回调里递归调用 `poll()`。
- **结果为 `TX_NO_ACK`**：控制帧可能已发出。不要盲目重发；应先调用 `requestLockState()` 确认车辆实际状态，再决定下一步操作。
- **`result == OK` 但 `reason == STATUS_MISMATCH`**：车端接受了指令，但锁态核验结果与预期相反；不要当作成功，后续步骤已被跳过。
- **只读锁态返回 `ACK_ONLY` / `lock_state == UNKNOWN`**：未在超时内形成稳定观测；可增加超时重试，但不应当作已确认。
- **连接/发现/鉴权失败**：查看 `reason`（如 `CONNECT_TIMEOUT`、`DISCOVER_FAILED`、`AUTH_REJECTED`）；确认车辆在 BLE 范围内、MAC 与密钥匹配，并检查车辆是否允许 BLE 连接。

## 安全与免责声明

- 本项目为非官方开源实现，与 BYD 及其关联公司无关，不包含厂商私有密钥或受版权保护的专有代码。
- 车辆控制涉及人身与财产安全：仅在您拥有或获得明确授权的车辆上使用，遵守当地法律法规与车辆保修条款。
- 上车测试请在安全环境中进行，确保车辆处于可操作状态、周围无人员与障碍物。任何控制指令的实际效果以锁态核验与车辆实际状态为准。
- 密钥、UID、PWD 与 DK 必须由宿主安全保存；因密钥泄露、误操作、蓝牙干扰或协议变更导致的损失由使用者自行承担。
