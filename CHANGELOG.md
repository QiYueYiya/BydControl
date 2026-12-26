# Changelog

## 1.0.0 - 2026-12-26

### Added

- 初始化 `BydControl` 库元数据：`library.properties`、`library.json`、`keywords.txt`、`LICENSE`、`README.md`。
- 添加 `src/byd_config.h`：集中定义会话、链路、鉴权、锁态核验、复合序列、重试、缓冲尺寸等常量，默认值与固件一致。
- 冻结 `src/port/BydLink.h` 传输适配接口：异步请求 + 事件/通知轮询，写完成事件携带 `may_have_sent` 语义。
- 添加 native 测试环境与 `MockBydLink` 骨架，覆盖常量核对、请求记录、事件与通知的出队语义。
- 添加 `extras/spike/ble_api_check`：基于 Arduino-ESP32 4.0.0 的 BLE API 编译验证工程与可选硬件探针。
- 添加 `docs/esp32-ble-4.0-api-notes.md`：记录本地 4.0.0 SDK 的客户端 API 核对结论与适配器约束。
- 添加 `docs/flow-plan.md`：库实施流程文档（范围、接口、状态机、时序、测试、阶段计划）。

### Phase 1 — 协议层

- 新增 `src/protocol/byd_crc.*`：统一 CRC8（0x07）与 CRC32（0xEDB88320）。
- 新增 `src/protocol/byd_legacy_crypto.*`：DH 种子派生、`transform16`、UID/PWD/订阅/控制帧、内置自检。
- 新增 `src/protocol/byd_legacy_frames.*`：唤醒/版本常量帧、流式重组、版本/KA/鉴权/控制回执解析。
- 新增 `src/protocol/byd_dk_codec.*`：CMAC、密钥派生、D6 交换、D8 鉴权、订阅/控制帧（计数器 65535→1）、回执解析与流式重组。
- 新增 `src/protocol/byd_lock_report.*`：`0x32` 锁态解码（含占位符与全零过滤）、稳定性窗口与核验结论。
- 新增 `src/port/byd_port.h/.c`：注入式加密原语钩子（AES-128 ECB/CBC、SHA-256）与 `byd_zeroize`；协议层不包含平台头文件。
- 测试：新增 `test_golden_vectors` 与 `test_lock_report` 套件及 `extras/tests/lib/host_crypto` 参考 AES/SHA-256 实现；固定 Legacy/DK 黄金向量、解析与任意分片重组用例；`test_config` 迁移到独立目录。native 共 18 个用例全部通过，ESP32-C3 协议层编译 0 警告。

### Phase 2 — 会话与控制状态机

- 新增 `src/byd_types.h`：密钥族、指令集与分类判定、结果/原因/锁态/接受码、状态与阶段、密钥与选项结构、回调与宿主发送门控类型。
- 新增 `src/control/byd_session_common.*`：回执环形缓冲按类型与 `[earliest, latest]` 到达窗口匹配（对齐固件 `wait_event`），发送前清空旧通知的辅助。
- 新增 `src/control/byd_session_legacy.*`：Legacy 非阻塞会话状态机（连接/发现/订阅/两次唤醒/版本/KA/UID/PWD/鉴权/控制/回执/40 ms 收尾/断开），时限与失败原因沿用固件。
- 新增 `src/control/byd_session_dk.*`：DK 非阻塞会话状态机（D5/D6/D8/控制/回执/断开），订阅后生成 8 字节应用 nonce，无 Legacy 收尾等待。
- 新增 `src/control/byd_controller.*`：请求队列（深度 4）、密钥校验与家族选择（首选族优先，否则 DK 优先于 Legacy）、单任务互斥、`poll()` 驱动、取消（发送前生效，发送后忽略）、结果回调与一次性读取、`last_lock_state` 占位。
- 新增 `src/port/byd_link_types.h` 与 `src/port/BydLinkBridge.*`：C 层链路词汇表与函数表，`BydLink`（C++）通过桥接供控制层调用，`BydLink.h` 接口保持不变。
- 扩展 `src/port/byd_port.h/.c`：新增 `byd_port_now_ms()`（64 位虚拟/平台时钟钩子）与 `byd_port_random()`（DK 应用 nonce 钩子）。
- 扩展 `extras/tests/mock_byd_link.h`：虚拟时钟调度器、可配置自动应答、逐笔写响应覆盖（`emit_done`/`status`/`may_have_sent`/`delay`）与回调钩子。
- 测试：新增 `test_session_scenarios` 28 个用例，覆盖 Legacy/DK 完整流程与各失败点、写超时/可能已发送不重发、旧回执与超过截止时间回执过滤、错误 cmd 忽略、拒绝码、队列满与顺序执行、发送前/后取消、回调内取消与再提交、`poll()` 重入保护、清空密钥路径不触碰链路，以及 12 轮随机事件 fuzz 收敛到 `Idle`。native 共 4 个套件 46 个用例全部通过，`-Wall -Wextra` 零警告。

### Phase 3 — 锁态核验、复合序列与重试（已完成）

- 新增 `src/control/byd_lock_state.*`：会话内锁态观察存储，按连接、鉴权时间与回执边界过滤 `0x32` 上报，复用协议层稳定性/结论判定（对应固件 `ble_vehicle.c`）。
- Legacy/DK 会话在锁车/解锁回执后进入非阻塞核验流程：65 ms 延迟、鉴权后 800 ms 门槛、订阅帧只发一次且失败不改变主结果、3200 ms 窗口；输出 `StatusConfirmed`/`StatusMismatch`/`AckOnly` 与 `verdict`，回执前的上报一律丢弃。控制回执被拒绝时主结果保持 `Rejected`/拒绝码，锁态结论另行通过 `on_lock_state` 报告。
- 新增只读锁态请求 `byd_controller_request_lock_state()`：超时裁剪到 1000–15000 ms（默认 6000），不发送控车帧，满足稳定性即结束；结果写入 `lock_state` 并通过回调与 `last_lock_state` 提供 `byd_lock_info_t`（状态、有效/稳定标志、结论原因、上报与忽略计数）。
- 协议层 `byd_lock_report_verdict()` 返回类型更名为 `byd_report_verdict_t`，避免与公开枚举 `byd_lock_verdict_t` 冲突；`test_lock_report` 同步更新。
- 测试：`test_session_scenarios` 新增 8 个锁态核验/只读用例，覆盖 Legacy/DK 确认与相反方向、仅回执超时、回执前观测忽略、慢回执 65 ms 订阅、只读确认/超时/下限裁剪/与指令排队互斥；原有场景用例改写为按帧位置驱动的脚本并更新核验后的写次数与耗时断言。native 4 个套件 54 个用例全部通过，`-Wall -Wextra` 零警告。
- 新增会话计划 `byd_session_plan_t`（主指令 + 可选 PRE/POST）与步骤状态 `byd_step_t`；控制器按请求选项生成计划（锁车支持 `power_off`/`close_windows` 与自定义 `0x09`/`0x0B`，解锁支持 `ac_after`）。
- 复合序列：同一会话内 PRE → 等待 `380 ms` → PRIMARY → 锁态核验 → 等待 `380 ms` → POST（关窗）；主结果只取 PRIMARY，锁态 `StatusMismatch`、主步骤拒绝/失败、取消、链路断开或预算不足时跳过 POST。新增 `BYD_STATE_SEQUENCE_WAIT`/`BYD_STAGE_SEQUENCE_WAIT`。
- 解锁联动空调：解锁成功后在同一连接立即发送 `AC_ON`；结果写入 `byd_result_info_t.ac_attempted`/`ac_result`，不改变解锁主结果与拒绝码；锁态不符或取消时跳过。
- Legacy 重试：仅非复合单指令任务、`FailBeforeTx` 且会话标记 `retryable`、未取消、尚未重试且满足剩余预算（`RETRY_MIN_MS = 4000 ms`）时，关闭会话并退避 250 ms 后重试一次；新增 `BYD_STATE_RETRY_BACKOFF`/`BYD_STAGE_RETRY_BACKOFF`，退避期间可取消；认证失败、`WRITE_FAILED`、`TxNoAck`、复合序列不重试。
- DK 缓存复用重建：会话复用 GATT 缓存句柄时，若控制发送前链路不可用、控制写返回未连接（未提交）或序列等待中断链且预算足够，失效缓存并重新连接/完整发现/鉴权一次后重发当前步骤；保留序列进度与主结果，同一会话仅重建一次。
- GATT 缓存：新增 `byd_gatt_cache_ops_t`/`byd_gatt_key_t`/`byd_gatt_handles_t`、`byd_controller_set_gatt_cache()` 与会话环境 `gatt_cache`；命中时跳过发现并直接使用缓存句柄，鉴权后保存，订阅失败、命中会话版本非法/超时、命中控制写异常/超时/可能已发送、控制或核验断链、DK 重建时失效；结果新增 `cached` 标记。
- 取消语义细化：发送后取消不改变已提交结果，但跳过尚未执行的 POST；PRE 已发后在序列等待中取消则以 `Cancelled` 结束且不发送主步骤。
- 测试：`test_session_scenarios` 新增 8 个复合/重试/重建/缓存用例（共 45 个），并更新链接失败与写结果用例对一次重试后的期望；native 4 个套件 62 个用例全部通过，`-Wall -Wextra` 零警告。

### Phase 4 — Arduino 外观与 ESP32 适配器

- 新增 `src/BydControl.h/.cpp`：平台无关的 Arduino 外观，提供 `BydControl`（`begin`/`end`/`poll`、密钥与配置、指令入队、取消/状态/结果读取）、`BydCallbacks`（函数指针 + `ctx`）、`BydGattCache`（`load/store/invalidate` 宿主缓存接口）与 `BydTxGate`；通过静态 trampoline 把 C 回调表桥接到控制器。`begin()` 在 `ARDUINO_ARCH_ESP32` 下自动安装 Arduino 端口钩子；`end()`/析构清零上下文。
- `src/control/byd_controller.*` 新增 `byd_controller_set_callbacks()`（传 `nullptr` 清空回调表）；`src/port/byd_port.h` 新增 `byd_port_arduino_install()` 声明。
- 新增 `src/port/byd_port_arduino.cpp`：面向 Mbed TLS 4 / ESP-IDF 6.1.1 使用 `<psa/crypto.h>` 实现 AES-128 ECB/CBC 与 SHA-256（`psa_import_key` + `psa_cipher_*`、`psa_hash_compute`），时钟用 `esp_timer_get_time()/1000`，熵源用 `esp_fill_random`，临时缓冲用 `byd_zeroize` 清零；`byd_port_arduino_install()` 幂等。检测到 `MBEDTLS_VERSION_MAJOR < 4` 时编译期报错。
- 新增 `src/port/BydEsp32BleLink.h/.cpp`：`BydLink` 的 Arduino-ESP32 4.0 适配器（编译开关 `BYD_CONTROL_ENABLE_ESP32_BLE`、`BYD_ESP32_TASK_STACK`、`BYD_ESP32_TASK_PRIORITY`、`BYD_ESP32_TASK_CORE`、`BYD_ESP32_CMD_DEPTH`）。
  - 静态分配通信任务（默认 4096 B 栈、优先级 1、core 0）与命令/事件/通知队列；请求非阻塞入队，满时投递 `Error(Busy)`。
  - 任务串行调用 `BLEClient::connect`（MAC 反转至 LSB 序、按 `addr_type` 选 Public/Random、传入剩余超时）、`discoverServices`（128 位服务 + Legacy `0x3008` 回退，校验 TX/RX/CCCD 句柄）、`subscribe(BLESubscription::Notify)`、`writeValue`（`canWriteNoResponse()` 优先无响应写，否则带响应写）与 `disconnect`。
  - 事件在入队时刻统一写入 `at_ms`；通知按 64 字节槽位分片入队，满则投递 `Error`。写超时置 `may_have_sent = true`，带响应写返回 `Fail` 也视为可能已发送；断连状态映射为 `BYD_LINK_ERR_NOT_CONNECTED`。
  - 仅支持单实例；`begin()` 仅在 BLE 未初始化时调用 `BLE.begin("BydControl")` 并在 `end()` 释放自有实例；不支持 GATT 缓存命中（默认不设置缓存）。
- 新增示例 `examples/Unlock`、`examples/LockWithSequence`、`examples/LockStateRead`、`examples/DkKey`（占位密钥、回调与 `poll()` 用法）。
- 测试：新增 `extras/tests/test/test_facade`（3 个用例：外观生命周期与队列/密钥清理、回调/结果/取消与 Legacy 重试耗时、`BydGattCache` 桥接与清空）；native 5 个套件 65 个用例全部通过，`-Wall -Wextra` 零警告。
- 验证：ESP32-C3 临时工程编译四个示例全部成功且零 `warning:`/`error:`；实测 `BydControl` 实例 2056 字节（`.bss.byd = 0x808`）、`BydEsp32BleLink` 实例 6256 字节（`.bss.bleLink = 0x1870`，含 4096 字节任务栈），示例整体 RAM 27,128 / 327,680 字节（8.3%）、Flash 约 706.5 KB / 1,310,720 字节（53.9%）。真车/回放与 `loop()` 阻塞实测待阶段 5。

### Phase 5 — 文档、打包与验收

- 重写 `README.md`：安装（Arduino IDE / PlatformIO）、硬件与接线说明、快速上手、四个示例说明、密钥注入与安全规则、`BydControl`/`BydCallbacks`/`BydTxGate`/`BydGattCache`/`BydEsp32BleLink`/`BydLink` API 参考、结果与枚举、时序与重试语义、与固件差异、资源实测、已知限制与免责声明。
- 扩展 `keywords.txt`：覆盖公开类、方法、结果/原因/状态/阶段/指令/接受码枚举与配置常量，已核对与源码一致。
- 新增 `docs/test-report.md`：测试环境、5 个套件 66 个用例结果、虚拟时钟断言数据、ESP32-C3 编译与内存数据、8.4 验收清单逐项核对、复现步骤与未完成项（真车/台架验证与 `loop()` 阻塞实测为记录例外）。
- 测试：`test_facade` 新增 `test_facade_wipes_key_material`（扫描对象内存，确认 `clearKeys()`/`end()`/析构后无 Legacy UID/PWD 与 DK 字节残留），native 5 个套件 66 个用例全部通过，`-Wall -Wextra` 零警告。
- 验证：ESP32-C3 清理库对象后重新编译四个示例全部成功、零告警；RAM 27,128 / 327,680（8.3%），Flash 706,475–706,679 / 1,310,720（53.9%）。
- 文档同步：`docs/flow-plan.md` 更新阶段 5 完成状态与实际结果。

### 变更 — Legacy 密码支持 28 位十六进制输入

- `BydLegacyKey.pwd` 改为 `char pwd[BYD_LEGACY_PWD_HEX_LEN + 1]`（28 个十六进制字符 + 结尾 `\0`），新增常量 `BYD_LEGACY_PWD_HEX_LEN = 28`；`BYD_LEGACY_PWD_LEN = 14` 仍表示解码后的协议字节数。
- 新增协议辅助 `byd_legacy_pwd_decode()`（大小写均可，要求结尾 NUL）；Legacy 会话初始化时缓存解码后的 14 字节用于密码帧与控制帧。
- 新增内联辅助 `bydLegacyKeySetPwd()`；`setLegacyKey()` 拒绝长度错误、非十六进制字符、缺少结尾 NUL、解码后全零的密码，旧版 14 字节原始密码格式不再接受。
- 示例、README、`keywords.txt` 与 native 测试同步为 28 位十六进制密码格式；5 个套件 66 个用例全部通过，`-Wall -Wextra` 零警告；ESP32-C3 四示例重新编译通过且零告警，`BydControl` 实例 2096 字节（`.bss.byd = 0x830`），示例 RAM 27,160 字节（8.3%）。

### 变更 — 精简库内文档

- 移除库内 `docs/` 目录（实施流程、测试报告与 API 核对笔记），库内只保留 `README.md`。
- 重写 `README.md`：只说明库提供的功能与使用方法；同步清理源码注释中对 `docs/` 的引用。
