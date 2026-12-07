# M1D-R2B3B · 确定性 CoreState Replay Engine 第一阶段实施报告

日期：2026-12-07。任务编号：`M1D-R2B3B-DETERMINISTIC-REPLAY`。

本轮只实现纯内部、只读、隔离的第一版 Replay Engine。未激活真实恢复、未覆盖生产 CoreLoop、未生成 RecoveryCertificate、未实现 Snapshot、未接入 DispatchGate、未产生任何发送资格。未 commit/push/reset/clean。

---

## 0. 结论先行

**R2-B3B 第一阶段实施结论：PASS。**

- 使用真实 R1 Scanner、C1 外层记录格式、R2-B1 Business Codec、真实 `CoreLoop::step` 与 Marker 历史配置，按 Journal 原始记录顺序重建隔离内部状态。
- 每个 TxInput 最多调用一次 `step`；每个 Decision 必须精确匹配 `event_seq + input_batch + input_last_sequence`；StepResult 全字段与可选 StateDigest 全字段逐项校验；任何分歧立即停止。
- Input-only 默认不应用；opt-in 内部重建也只允许最后一个业务事件，且永不产生 Complete/Ready/发送资格。
- 失败时不暴露半有效可信 CoreState（`state_view == nullptr`），只保留有界诊断与已验证前缀计数。
- Debug / Release / MSVC ASan 全量 CTest 均为 **695/695 PASS**；Replay 专项 **43/43 PASS**；`/W4 /WX` 零编译告警。
- 未发现 P0/P1。存在 P2/P3 限制，均不阻断独立验收。

本报告不构成 B3B 封板，也不构成 R3/R4 授权。最终结论仍需独立验收。

> 2026-12-07 接受性修复后更新：Replay 专项 48/48、全量 700/700；P2-1（`RequireForEveryEvent` 对已应用尾部 Input-only）已关闭。本轮修复内容、红绿证据与最终结论见 `M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md`。本文件其余章节保留首批实施时的历史语义；P3 表述已按 §11 与本轮修复报告修订。

---

## 1. Git 基线与本轮全部修改

### 1.1 实际基线

| 项 | 值 |
|---|---|
| 仓库 | `D:\HFT Market Making & Execution Infrastructure` |
| 分支 | `main` |
| HEAD | `104fb5e6c00234ef8901235a72896035804a2c77` |
| origin/main | 同一 commit |
| 基线工作区 | 已有 C1/C2/C3/R1/R2-B0/B1/B2A 相关 tracked/untracked 修改；本轮开始前未清理、未重置 |

### 1.2 本轮新增

| 文件 | 性质 |
|---|---|
| `include/p03/core_replay.hpp` | Replay API、结果结构、只读状态视图 |
| `src/core_replay.cpp` | Replay Engine 实现 |
| `tests/core_replay_tests.cpp` | 43 个 Replay 专项测试 |
| `project03/CMakeLists.txt` | 本轮仅追加 `core_replay.cpp`（持久化库/测试库）与 `core_replay_tests.cpp`（测试目标）；该文件在轮次开始前已带有 R2-B2A 的 `journal_coordinator.cpp` 工作区修改，本轮未改动其语义 |
| `project03/docs/M1D_R2B3B_REPLAY_ENGINE_REPORT.md` | 本报告 |
| `project03/evidence-local/2026-12-07-m1d-r2b3b/` | 本轮真实日志、命令、退出码、源码 SHA256 |

### 1.3 未修改

- C1/C2/C3 持久化契约、Journal 线格式、CRC/尾标、Durable/ACK 语义。
- `JournalWorker` / `JournalWriter` / `JournalAdmissionQueue` / `JournalFile`。
- `JournalCoordinator` 的 Write-Ahead 顺序与故障语义。
- `CoreLoop` / OMS / Risk / Funds / Position / Ledger 业务语义。
- R1 Scanner、R2-B1 Codec 的既有行为。
- 已封板测试断言。
- 未新增线程、未新增发送路径、未修改生产入口。

### 1.4 源码 SHA256（本轮最终）

```text
6AD34C5EC7E34465497A6C6C0C3F28137E1D1B46E73DE68B3103FB5D4905D23D  project03\include\p03\core_replay.hpp
2029C98F0FDC7A98C3E16C3D93F07456D71DD2411DCF4244061B13F24651AA69  project03\src\core_replay.cpp
B799DBA1017574DDCE13831BED526960BDBF6684C50ACCA17FE38BFA3663BE4C  project03\tests\core_replay_tests.cpp
3A16FF5D3293AE9C3AD490AE962EB63A901BEBCB55B87579C878484083DA9713  project03\CMakeLists.txt
```

证据目录：`project03/evidence-local/2026-12-07-m1d-r2b3b/source-hashes.txt`。

---

## 2. Replay API

新增头文件 `include/p03/core_replay.hpp`，最小接口如下：

```cpp
enum class ReplayMode { EvidenceStrict, InternalStateReconstruction };
enum class DigestPolicy { VerifyWhenPresent, RequireForEveryEvent };
enum class ReplayStatus { EmptyJournal, MarkerOnly, Complete, Partial, Failed };
enum class ReplayFailure { None, JournalScan, MissingMarker, MarkerLayout, MarkerConfig,
    UnsupportedLayout, UnsupportedSchema, UnknownRecordType, UnknownEventKind, SequenceGap,
    DuplicateEvent, DuplicateRecord, DecisionMissing, DecisionGap, DecisionAssociation,
    DecisionMismatch, DigestMismatch, DigestWithoutDecision, DigestCoverageGap, ConfigMismatch,
    IdentityMismatch, EpochMismatch, ResourceFailure, StepException, InternalFailure };

struct ReplayOptions {
    JournalScanLimits scan_limits{};
    ReplayMode mode{ReplayMode::EvidenceStrict};
    DigestPolicy digest_policy{DigestPolicy::VerifyWhenPresent};
    std::optional<JournalIdentity> expected_identity{};
    std::optional<CoreConfig> expected_config{};
    std::optional<std::uint64_t> expected_run_id{};   // 最小扩展：外部已知 run_id 时校验
    std::size_t max_diagnostics{16};
};

ReplayResult replay_journal_bytes(std::span<const std::byte>, const ReplayOptions& = {});
ReplayResult replay_journal_file(const std::filesystem::path&, const ReplayOptions& = {});
```

`ReplayResult` 为 move-only，包含：

- `ReplayStatus status`、`ReplayFailure failure`；
- `journal_identity`、`writer_epoch`；
- `ReplayMarkerInfo marker`；
- `ReplayCoverage coverage`；
- `ReplayTailInfo tail`；
- `ReplayUncertainty uncertainty`；
- 固定 16 项 `diagnostics` + `diagnostic_count` + `diagnostic_total`；
- `final_canonical_size` / `final_canonical_crc32`；
- 恒为 false 的 `external_effects` / `certificate_generated` / `dispatch_gate_touched`；
- `diagnostic_only`（Failed 为 true）；
- `std::unique_ptr<ReplayStateView> state_view`。

`ReplayStateView` 只暴露：

- `const CoreState& state()`；
- `const CoreConfig& config()`；
- `const BusinessScope& scope()`；
- `canonical_state()`；
- `last_event_seq()` / `last_core_sequence()` / `last_ingress_sequence()` / `last_logical_time()`。

**不提供** `CoreLoop&`、可变 `CoreState&`、attach/restore/merge 到生产、DispatchGate、RecoveryCertificate、Snapshot 或任何发送接口。

`replay_journal_file` 使用 Windows 只读句柄（`GENERIC_READ`、share mode 0），有界读取同一 buffer，再在同一 buffer 上执行 R1 扫描与解码，避免 scan/decode TOCTOU；不写文件、不截断、不修复尾部。

测试专用的 allocation fault seam 仅在 `P03_TESTING` 编译单元中存在，生产持久化库不包含该符号。

---

## 3. Marker / Config 验证

实现逐项核查：

1. **位置与唯一性**：RecoveryMarker 必须是第 1 个 Batch 的第 1 条 Record（batch=1、record sequence=1、batch index=0、单记录 Batch）。后续再次出现 Marker、或 Marker 出现在多记录 Batch 中，均 `MarkerLayout` Failed。
2. **Journal identity / writerEpoch**：Header identity 与 R1 扫描一致；每个 Batch 的 writer journal/epoch 必须与 Header 一致；可选 `expected_identity` 额外校验，分别映射 `IdentityMismatch` / `EpochMismatch`。
3. **run_id**：Marker 的 `run_id` 被记录；调用方可传 `expected_run_id` 进行精确比较，不匹配 Failed。文件本身不提供独立 run authority，未提供期望值时只保留为外部事实。
4. **完整 CoreConfig**：只使用 Marker 反序列化出的历史 `CoreConfig`；不使用当前进程默认配置。`expected_config` 只用于比较，不替代 Marker。
5. **TradingDay / Calendar / Anchor**：显式检查 `config.contract.day == config.anchor.day`；Calendar 版本与窗口随完整 config 字节参与 config digest；DayBoundary 不修改 anchor/config。
6. **初始 event_seq**：要求 `initial_event_seq == 1`。
7. **config digest（派生属性）**：线格式只在 Marker 尾部保存 config 字节的 CRC32；decoder 校验后把它填入 `marker.config_digest`。因此 Replay 侧 `business_config_crc32(config) == marker.config_digest` 是对同一批 config 字节的一致性检查，不是独立的第二认证源。真正的独立字段是 StateDigest 的 `config_digest`，它在 §6.2 逐项比较。Marker 解码本身也已验证 config 字节 CRC。
8. **initial canonical CRC**：用 Marker config 构造隔离 `CoreLoop`，计算初始 `canonical_state()` 的 CRC32，必须等于 `marker.initial_canonical_crc32`。
9. **初始状态与 ID 起点**：`canonical_state` 覆盖 `sequence_`、`last_time_`、mode、positions、orders、funds、quarantine、观测、以及四个 ID 序列的 next serial/exhausted。初始 CRC 匹配因此同时覆盖 ID 起点。
10. **外部 latch/loss 事实**：Marker 的 `recovery_epoch/loss_generation/latch_version` 非零时，记录为外部事实（`marker_external_latch_state_present=true`），不注入 CoreState，且不宣称 Complete（业务事件存在时降为 Partial）。

任何 Marker 缺失、位置错误、单记录不变量失败、config CRC/digest 失败、初始 CRC 失败、config 无法构造 CoreLoop，均在 step 之前停止。

---

## 4. Journal 顺序与事务关联

### 4.1 输入与顺序

- 只接受 R1 `Clean` 或 `TailIncomplete` 的 verified prefix（`complete_bytes`）。
- R1 `Empty` → `EmptyJournal`（`MissingMarker`）；其余扫描状态 → Failed（`JournalScan`，资源类映射 `ResourceFailure`）。
- 按 Journal Batch 严格递增、Batch 内 Record 严格递增处理；不使用 `StepHarness`，不按 LogicalTime 排序，不使用墙钟。
- `Journal Record Sequence` 与业务 `event_seq` 分别维护：
  - Journal sequence 用于 Batch/Record 连续性；
  - `event_seq` 必须从 Marker 的 1 开始严格 +1。
- v1 严格单记录 Batch：Marker、TxInput、TxDecision、StateDigest 各自独占一个 Batch。任何多记录业务 Batch → `UnsupportedLayout`（Marker 多记录 → `MarkerLayout`）。
- `DispatchIntent(3)` / `ReservationDelta(4)` 不属于 v1 Replay，显式 `UnsupportedLayout`，不跳过。

### 4.2 事务关联

每个 TxDecision 必须精确匹配：

- `decision.event_seq == input.event_seq`；
- `decision.input_batch == input batch number`；
- `decision.input_last_sequence == input batch last record sequence`。

任一项不匹配为 `DecisionAssociation`；不存在“只按裸 event_seq 猜测归属”的路径。orphan Decision、缺失 Decision、Input-only 中间插入、event_seq gap/duplicate、Journal Batch/Record gap，均显式失败，不跳过、不重排、不自动修复。

### 4.3 StepResult

每个已关联事务调用一次 `CoreLoop::step(input.event, input.logical_time)`，保留原始 LogicalTime、完整 BusinessEvent、Marker 历史 Config。逐字段比较：

`error`、`applied`、`admission`、`command(instance/serial)`、`core_sequence`、`ingress_sequence`、`order`（存在性 + instance/serial）、`cancel`（存在性 + instance/serial）。

不根据 Decision 的 `error`/`applied` 过滤事件；Reject / Blocked / NotImplemented 仍执行并验证 ingress/sequence/quarantine 事实。

---

## 5. Input-only 行为

默认 `ReplayMode::EvidenceStrict`：

- 完整尾部 TxInput 若无可信关联 TxDecision，**不调用 step**；
- 已验证状态只推进到最后一个 Decision-verified 事务；
- 结果 `Partial`，`input_only_tail=true`、`decision_missing=true`、`input_only_applied=false`；
- `coverage.unverified_event_range = {event_seq, event_seq}`；
- 不宣称所有 Durable 业务输入均已应用。

opt-in `ReplayMode::InternalStateReconstruction`：

- 仅当该 Input 是 verified prefix 中最后一个业务事件、`event_seq` 连续、无 Decision、无覆盖该事件的 Digest、无后续 Input 时，应用一次 `step`；
- 默认 `DigestPolicy::VerifyWhenPresent` 下结果仍为 `Partial`；标记 `input_only_applied=true`、`step_outcome_recorded=false`、`input_may_be_unstepped_or_stepped=true`、`needs_external_reconciliation=true`；
- 若调用方同时要求 `DigestPolicy::RequireForEveryEvent`，该已应用 Input-only 是“已应用事件”，必然缺少所要求的 Digest，因此必须 `Failed/DigestCoverageGap`，不得被 `Partial` 掩盖；证据计数与缺口位置仍保留；
- 永不 `Complete`、永不 Ready、永不产生发送资格。

中间 Input-only（后面仍有 Input/事务）→ `DecisionMissing` Failed；Input-only 后出现 Digest → `DigestWithoutDecision` Failed；多个尾部 Input-only → 第一个后遇到下一个 Input 即 `DecisionMissing` Failed（`DecisionGap` 仍为保留分类，见 §11 P3）。

---

## 6. Decision / Digest 校验

### 6.1 Decision

- 先验证关联字段（event_seq/input_batch/input_last_sequence），再执行 step。
- StepResult 任一字段不一致 → `DecisionMismatch`，立即停止并记录首个差异字段、记录值与重放值。
- 不跳过、不修正、不重试 step。

### 6.2 StateDigest

存在时逐项校验：

- `through_event_seq` 必须等于当前 Decision-verified event_seq；
- `core_sequence` 必须等于该事件 `StepResult.core_sequence`（**不是** CoreLoop 累计 `sequence_`）；
- `canonical_size`、`canonical_crc32` 必须等于重放后的 `canonical_state()`；
- `config_digest` 必须等于 Marker config 重算值；
- `trading_day` 必须等于 Marker `config.anchor.day`；
- `anchor_epoch` 必须等于 Marker `config.anchor.epoch`。

Digest 必须紧跟其 Decision、位于下一 Input 之前；重复 through event、覆盖不连续、无 Decision 的 Digest 均显式失败。

`DigestPolicy::VerifyWhenPresent`（默认）：

- Digest 缺失不单独判失败，但 `digest_absent=true`、`digest_verified=0`、`digest_coverage_complete=false`、`reservation_id_unverified=true`；
- 部分事件有 Digest、部分没有 → `digest_coverage_gap=true`，状态降为 `Partial`。

`DigestPolicy::RequireForEveryEvent`：

- 任一已应用事件缺 Digest → `DigestCoverageGap` Failed；这包括 opt-in 已应用的尾部 Input-only（该事件不可能有 StateDigest，因为带 pending Decision 的 Digest 会先被拒绝为 `DigestWithoutDecision`）；
- 强制失败优先于 Input-only/TailIncomplete 的 `Partial`；失败结果保留 `applied_steps`、`digest_verified`、`digest_coverage_gap` 与缺口位置，但不暴露 `state_view`；
- 只有每个已应用事件都有匹配 Digest 才允许 Complete；
- 未被应用的 Input-only（默认 `EvidenceStrict`）不属于“已应用事件”，因此仍可保持 `Partial`。

CRC32 仅用于分歧检测，不构成密码学完整性证明。

---

## 7. ReplayResult 状态与覆盖语义

| 状态 | 含义 |
|---|---|
| `EmptyJournal` | 合法 Header、无 Marker；不可重放 |
| `MarkerOnly` | Marker 验证通过、无业务记录；内部初始状态可重建，外部覆盖未评估 |
| `Complete` | 所有业务事件都有匹配 Decision；无 Input-only、无 TailIncomplete、无 Digest 覆盖缺口；**仅表示内部重放完整** |
| `Partial` | Decision-verified 前缀存在，但存在未应用的 Input-only、TailIncomplete、非强制策略下的 Digest 混合覆盖、或 Marker 外部 latch/loss 事实 |
| `Failed` | 完整性/关联/Decision/Digest/配置/资源失败；包括 `RequireForEveryEvent` 下已应用事件（含 opt-in Input-only）缺少必需 Digest；不暴露 state_view |

关键语义：

- `Complete` 不等于 Ready/Consistent/DispatchEligible；`ReplayResult` 不含任何 Ready/Dispatch/Certificate 字段。
- `coverage.decisions_complete` 的定义是“verified prefix 内所有已发现的 Input 都有 verified Decision”；没有 Input 时（MarkerOnly）为真，是空真值，不表示 Journal 或外部完整。
- `needs_external_reconciliation`、`external_truth_unverified`、`durable_ack_not_reconstructible` 在进入 `finalize` 的结果（MarkerOnly/Complete/Partial）中为 true；`EmptyJournal` 与在 finalize 前失败的 `Failed` 结果为 false，但这些结果已 `diagnostic_only=true` 且没有 `state_view`，不构成恢复输入。
- Failed 时 `state_view == nullptr`、`diagnostic_only=true`；coverage 仍保留失败前已验证前缀计数，便于定位，但不能作为恢复结论。
- `last_core_sequence()` 是最后一个 StepResult.core_sequence；非 critical Reject / OutOfOrderTime 的 StepResult.core_sequence 可以为 0，这与 StateDigest.core_sequence 语义一致。
- 诊断固定上限 16，`diagnostic_total` 只计数，不无界增长。

---

## 8. 隔离与零外部发送证据

结构性隔离：

- Replay Engine 只组合 R1 只读扫描、C1 解码、R2-B1 Codec、隔离 `CoreLoop`。
- 不引用/不调用 JournalWorker、Writer、File 写入、LocalAdapterSession、DispatchGate、CTP、网络。
- 不启动线程；不执行文件写；`replay_journal_file` 只读打开并做稳定性检查。
- 不提供 attach/merge/restore-into-production API；`ReplayStateView` 只读。
- `external_effects` / `certificate_generated` / `dispatch_gate_touched` 恒为 false。
- 测试 `CORE_REPLAY_failure_does_not_pollute_production_state` 明确验证：失败重放与成功重放均不改变独立生产 `CoreLoop` 的 canonical state。
- 测试 `CORE_REPLAY_zero_external_send_and_no_dispatch_eligibility` 验证结果无外部副作用标志且状态只读可访问。

---

## 9. 确定性测试矩阵

Replay 专项共 **43** 个测试，覆盖任务要求 32 项并增加 Marker run_id / external latch / Digest policy 等边界。

| 任务项 | 测试 |
|---|---|
| Marker-only | `CORE_REPLAY_marker_only` |
| 单事件完整事务 | `CORE_REPLAY_single_transaction_complete` |
| 多事件连续事务 | `CORE_REPLAY_multi_transaction_complete` |
| 全部 16 类 BusinessEvent | `CORE_REPLAY_all_16_business_events` |
| Reject / Blocked / NotImplemented | `CORE_REPLAY_reject_blocked_notimplemented` |
| 不同 LogicalTime、相同 Journal 顺序 | `CORE_REPLAY_logical_time_preserved_over_journal_order` |
| 同 LogicalTime、不同 event_seq | `CORE_REPLAY_same_logical_time_distinct_event_seq` |
| ID 确定性 | `CORE_REPLAY_id_determinism` |
| TradeKey 去重 | `CORE_REPLAY_trade_key_dedup` |
| TradingDayBoundary | `CORE_REPLAY_trading_day_boundary` |
| 正确 Decision | 单/多事件与 all-16 测试 |
| Decision 字段不一致 | `CORE_REPLAY_decision_field_mismatch` |
| Decision 指向错误 Input Batch | `CORE_REPLAY_decision_wrong_input_batch` |
| Decision 指向错误 Input LastSequence | `CORE_REPLAY_decision_wrong_input_last_sequence` |
| 业务 event_seq gap | `CORE_REPLAY_event_seq_gap` |
| 业务 event_seq duplicate | `CORE_REPLAY_event_seq_duplicate` |
| Journal record/batch sequence gap | `CORE_REPLAY_journal_sequence_gap` |
| 多记录 Input Batch 拒绝 | `CORE_REPLAY_multi_record_input_batch_rejected` |
| 有 Digest 且匹配 | `CORE_REPLAY_digest_matches` |
| Digest CRC 不匹配 | `CORE_REPLAY_digest_crc_mismatch` |
| Digest core_sequence 语义 | `CORE_REPLAY_digest_core_sequence_semantics` |
| Digest 缺失覆盖表达 | `CORE_REPLAY_digest_missing_coverage` |
| Digest 每事件必需策略 | `CORE_REPLAY_digest_policy_require_for_every_event` |
| 最后一个事务 Input-only | `CORE_REPLAY_input_only_tail_strict` / `..._internal_reconstruction` |
| 中间 Input-only | `CORE_REPLAY_input_only_mid_journal_failed` |
| TailIncomplete | `CORE_REPLAY_tail_incomplete_partial` |
| Marker Config 不匹配 | `CORE_REPLAY_marker_config_mismatch_expected` |
| Anchor / TradingDay 不匹配 | `CORE_REPLAY_marker_trading_day_mismatch` |
| 截断或损坏 payload | `CORE_REPLAY_marker_config_crc_corrupted`、`CORE_REPLAY_truncated_business_payload`、`CORE_REPLAY_unsupported_record_schema` |
| allocation failure | `CORE_REPLAY_allocation_failure` |
| 重放期间外部发送为零 | `CORE_REPLAY_zero_external_send_and_no_dispatch_eligibility` |
| 重放失败不污染生产 CoreState | `CORE_REPLAY_failure_does_not_pollute_production_state` |
| ReplayResult 不产生 DispatchEligible | `CORE_REPLAY_zero_external_send_and_no_dispatch_eligibility` + 结果字段审计 |
| 附加 | `CORE_REPLAY_empty_journal`、`..._identity_and_epoch_mismatch`、`..._marker_duplicate_layout`、`..._marker_multi_record_layout`、`..._digest_without_decision`、`..._orphan_decision`、`..._marker_run_id_expected`、`..._marker_external_latch_is_not_complete`、`..._replay_twice_is_deterministic` |

测试数据优先使用真实 `JournalCoordinator` 生成（Marker-only、单事件、多事件、all-16、Digest、身份场景）；负向用例使用正式 `encode_journal_*` / `encode_business_*` 线格式构造与受控篡改，不依赖非正式假数据。

---

## 10. Debug / Release / MSVC ASan

本轮真实执行（2026-12-07）：

| 配置 | 全量 CTest | 专项 | 编译 |
|---|---|---|---|
| Debug | **695/695 PASS**，exit 0 | Replay 43/43；相关套件 231/231 | `/W4 /WX`，零告警 |
| Release | **695/695 PASS**，exit 0 | — | `/W4 /WX`，零告警 |
| MSVC ASan (RelWithDebInfo) | **695/695 PASS**，exit 0；ASan 无报告 | — | `/fsanitize=address /Zi`，`/W4 /WX`，零告警 |

- 全量测试数 = 原 652 + 本轮 43。
- ASan 运行环境：MSVC ASan runtime + UCRT 在 PATH，`ASAN_OPTIONS=abort_on_error=1`。
- TSan：本环境无 Clang/TSan 工具链，MSVC 不提供 ThreadSanitizer，如实记录为“不可用/未执行”，未用历史结果替代。

真实命令、退出码与日志位于：

`project03/evidence-local/2026-12-07-m1d-r2b3b/`

包括 `ctest-debug.log`、`replay-focused.log`、`focused-suites.log`、`release-*.log`、`asan-*.log`、`asan-environment.txt`、`source-hashes.txt`。

---

## 11. P0 / P1 / P2 / P3

### P0（零）

未发现：

- 未把不完整日志宣称为完整恢复；
- 未重放旧意图产生外部发送；
- 未接受错配 ID/交易日/配置；
- 未忽略或修正 Decision/Digest 分歧；
- 未把不确定状态宣称为 Ready/DispatchEligible；
- 未把部分状态泄漏到生产 CoreLoop；
- 未修改 C1/C2/C3 封板语义。

### P1（零）

未发现：

- Marker 缺失/非首记录/重复被接受；
- Input-only 被静默应用或中间 Input-only 被跳过；
- Decision 仅按 event_seq 关联；
- Digest 缺失被当作已验证；
- 未知 record/event/schema 被跳过；
- Reject/Blocked/NotImplemented 被过滤；
- `core_sequence` 被误当累计 sequence；
- LogicalTime 被排序或替换；
- TailIncomplete 被静默抹除；
- scan/decode 双重读取导致 TOCTOU。

### P2（非阻断，需后续阶段处理）

1. `canonical_state()` 是实现定义字符串，跨编译器/平台不保证逐字节一致；当前仅在同一构建/实现内重放与比对。
2. CRC32 非密码学证明，只能检测分歧，不能证明外部真实性。
3. Marker 未持久化“每步是否必须有 Digest”的策略；默认 `VerifyWhenPresent`，要求全覆盖只能由调用方显式 `RequireForEveryEvent`。
4. v1 仅支持单记录 Batch；多记录业务 Batch 明确不支持。
5. Reservation ID 无逐事件 Decision 字段；无 Digest 时标记 `reservation_id_unverified`，有 Digest 时由 canonical 覆盖。
6. Marker 的 run_id 只有可选外部期望值可校验；文件本身不能独立证明运行身份。
7. 全量重放耗时/文件大小随事件数增长；本轮未承诺 SLA，也未实现 Snapshot。
8. TSan 未执行。

### P3（改进项）

1. 诊断字段截断到 192 字符，固定 16 条；更细的批量诊断可能丢失。
2. 未做 fuzz/长时间 Soak。
3. `ReplayFailure::DecisionGap` 目前作为保留分类，未单独触发路径；当出现多个尾部 Input-only 时，实际在第二个 Input 到达处返回 `DecisionMissing`。R2-B3A 契约矩阵 #33 的 `DecisionGap` 是设计期名称，当前实现以 `DecisionMissing` 保持 fail-closed，语义一致但枚举名称不同。
4. `last_core_sequence` 对非 critical Reject/OutOfOrderTime 为 0，这是 StepResult 语义，不是 CoreLoop 累计序列；文档已明确。
5. 未实现周期 Digest 或多事件边界 Digest；当前严格按 Producer 逐事件节拍。

---

## 12. 是否具备独立验收条件

**具备独立验收条件（PASS，第一阶段）。**

理由：

- 已有真实、可复现的 Debug/Release/ASan 全量结果，不是历史日志替代；
- Replay 专项 43/43，覆盖任务要求的 32 项及关键边界；
- Marker/Config、事务关联、Decision/Digest、Input-only、TailIncomplete、资源安全、隔离与零外部发送均有实现与测试证据；
- 未修改任何已封板持久化/CoreLoop 语义；
- 失败路径不暴露可信半状态，不产生 Ready/DispatchEligible。

独立验收应重点复核：

1. Marker 历史 Config 与初始 CRC 的构造路径是否确实不使用当前进程默认配置；
2. Decision 关联是否始终同时校验 `event_seq + input_batch + input_last_sequence`；
3. `StateDigest.core_sequence` 是否始终解释为 StepResult.core_sequence；
4. Input-only 两种模式的边界是否严格只允许尾部一次应用；
5. Failed 时 `state_view == nullptr` 与 `diagnostic_only=true`；
6. 全量测试日志与源码 SHA256 是否与本报告一致。

**本轮完成后按授权暂停。不进入 R2-B4、R3 或 R4；不自行宣布 B3B 封板；不 commit/push/reset/clean。**
