# M1D-R2B3B · Replay Engine 最终独立验收

日期：2026-12-07
任务：`M1D-R2B3B-INDEPENDENT-ACCEPTANCE`
仓库：`D:\HFT Market Making & Execution Infrastructure`
性质：只读源码审查 + 确定性重放 + 故障安全 + 证据完整性复核；本轮未修改生产源码、测试或 CMake，未 commit/push/reset/clean，未进入 R2-B4/R3/R4。

**结论：CONDITIONAL PASS。**
未发现 P0/P1；默认 `EvidenceStrict` 路径满足“只暴露有明确 Journal 覆盖证据、确定性一致、无外部副作用的内部 CoreState”的最高标准。发现 2 项 P2（opt-in `RequireForEveryEvent` 对已应用 Input-only 的严格性未落实；CRC32 非密码学认证的已知边界）及若干 P3/证据措辞问题，正式封板前需处置或书面接受。

---

## 1. Git 状态

| 项 | 值 |
|---|---|
| 分支 | `main` |
| HEAD | `104fb5e6c00234ef8901235a72896035804a2c77` |
| origin/main | 同一 commit |
| tracked 修改 | `project03/CMakeLists.txt`、`project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`、`project03/tests/journal_worker_tests.cpp` |
| untracked（与本轮相关） | `project03/include/p03/core_replay.hpp`、`project03/src/core_replay.cpp`、`project03/tests/core_replay_tests.cpp`、`project03/docs/M1D_R2B3A_REPLAY_CONTRACT.md`、`project03/docs/M1D_R2B3B_REPLAY_ENGINE_REPORT.md`、`project03/include/p03/journal_coordinator.hpp`、`project03/src/journal_coordinator.cpp`、`project03/tests/journal_coordinator_tests.cpp`、`project03/tests/test_header_compile.cpp` |
| 其他 untracked | R2-B2A 报告、`.idea/`（与本轮无关） |

**证据完整性事实：** R2-B3B 的实现、测试、契约与报告均尚未 commit；`CMakeLists.txt` 为 tracked-but-modified。HEAD 与 origin/main 相同只说明基线未变，不代表本轮审查的 B3B 工件已进入 Git 历史。正式封板必须把本节审查过的确切字节集 commit/tag，否则 SHA256 只能绑定工作区。

本轮独立验收新增证据目录：

`project03/evidence-local/2026-12-07-m1d-r2b3b-acceptance/`

源码 SHA256（与实施报告 §1.4 完全一致）：

```text
6AD34C5EC7E34465497A6C6C0C3F28137E1D1B46E73DE68B3103FB5D4905D23D  project03\include\p03\core_replay.hpp
2029C98F0FDC7A98C3E16C3D93F07456D71DD2411DCF4244061B13F24651AA69  project03\src\core_replay.cpp
B799DBA1017574DDCE13831BED526960BDBF6684C50ACCA17FE38BFA3663BE4C  project03\tests\core_replay_tests.cpp
3A16FF5D3293AE9C3AD490AE962EB63A901BEBCB55B87579C878484083DA9713  project03\CMakeLists.txt
```

相关上游源码 SHA256（本轮复核）：

```text
DDBD6D6AD24C96D1F4F6DAB6BF511D3D86D954E882034607CC96EBA445C373B1  project03\include\p03\journal_coordinator.hpp
3FCD9224460E49EBB7E1AF2503CA8A1DAA581A9CEC5B9193E02611B1E9C56EF6  project03\src\journal_coordinator.cpp
18F73CF0C1F4BE57557A0A212C4B5A0F41722FA7946A201D7AF7062FFE13CBA7  project03\src\journal_scan.cpp
8C766FFE4D6AE62399321CB48307EC108653A1076C8289A74724E4FA69606B97  project03\src\journal_format.cpp
613FA547668F490A9EF52F5EF0013E22FE4CDF8D36E5A380D7827B8CC8F2F4C3  project03\src\business_journal_codec.cpp
500E6D40229BEBD0BAD7AB3277AC79F5454D673835AB4644262413E1F31DBE9B  project03\src\core.cpp
```

已复核的上游契约/设计：R2-B3A 重放契约、R2-B3B 实施报告、R1 Scanner、B1 Business Codec、B2A JournalCoordinator、CoreLoop/StepResult/canonical_state、V1.1 `REPLAY` 条款、ADR006（旧意图不自动外发）、M1D Recovery/Dispatch 设计。未以实施报告代替源码审查。

---

## 2. Marker 验证证据

实现位置：`src/core_replay.cpp:265-356`（`process_marker`）、`src/journal_format.cpp:85-115`、`src/business_journal_codec.cpp:639-690`。

| 要求 | 实现事实 | 结论 |
|---|---|---|
| 必须为 batch 1 record 1 | `marker_seen_` 拒绝重复；`batch_index != 0`、`batch.batch != 1`、`record.sequence != 1` 均 `MarkerLayout`（`core_replay.cpp:268-272`） | PASS |
| 缺失 Marker | header-only → `EmptyJournal`+`MissingMarker`（`:620-623`）；有业务记录但无 Marker → 各 process_* 返回 `MissingMarker`（`:377-380,419-422,484-487`）；循环结束无 Marker → `MissingMarker`（`:733-739`） | PASS |
| 重复 Marker | 第二 Marker 触发 `marker_seen_` → `MarkerLayout`（`:268`）；测试 `CORE_REPLAY_marker_duplicate_layout` | PASS |
| 错位 Marker | 非首 Batch/非首 Record/多记录 Batch 均拒绝；`CORE_REPLAY_marker_multi_record_layout` 覆盖 record 1 为 Input、record 2 为 Marker | PASS |
| 完整历史 CoreConfig | 仅用 `marker.config` 构造隔离 `CoreLoop`（`:330-335`）；`expected_config` 只比较、不替代（`:317-329`）；无当前默认配置路径 | PASS |
| config CRC/digest | Marker 解码时对 config 字节做 CRC 校验（`business_journal_codec.cpp:680-683`）；Replay 重新 `business_config_crc32(marker.config)` 并与 `marker.config_digest` 比较（`:291-299`） | PASS（见 P3-3：该字段由 config CRC 派生，不是独立持久化字段） |
| initial canonical CRC | 用 Marker config 构造 CoreLoop，`canonical_state()` CRC 必须等于 `initial_canonical_crc32`（`:336-345`）；`canonical_state` 含 `sequence_/last_time_/mode/IDs/positions/...`（`core.cpp:481-525`） | PASS |
| initial_event_seq | 必须为 1（`:300-304`） | PASS |
| TradingDay/Anchor | 强制 `config.contract.day == config.anchor.day`（`:311-316`）；CoreLoop 构造再次强制 contract/anchor 一致（`core.cpp:51-52`）；Digest 的 `trading_day/anchor_epoch` 与 anchor 比较（`:546-555`） | PASS |
| Journal Identity / WriterEpoch | Header 与每个 Batch 的 writer journal/epoch 一致（`:696-708`）；可选 `expected_identity` 分别映射 `IdentityMismatch/EpochMismatch`（`:249-262`） | PASS（Marker 本身不含 journal identity/epoch，文件无法独立证明 run 身份；`run_id` 仅可选 `expected_run_id` 校验） |
| 外部 latch/loss 事实 | `recovery_epoch/loss_generation/latch_version` 非零时记录 `marker_external_latch_state_present=true`，不注入 CoreState（`:350-354`）；有业务事件时降为 `Partial`（`:793-798`） | PASS（设计边界：不重建 latch，R3 前必须对账） |

独立探针补充验证（`replay_probe.cpp`，非正式测试）：

- `marker_wrong_initial_crc` → `Failed/MarkerConfig`，字段 `marker.initial_canonical_crc32`，`state_view=null`，`marker.initial_crc_ok=false`。
- `missing_marker_with_business_record` → `Failed/MissingMarker`，`applied_steps=0`。
- `marker_only_status` → `MarkerOnly`，`initial_crc_ok=true`，`state_view` 存在，`last_event_seq=0`，`external_truth_unverified/durable_ack_not_reconstructible/needs_external_reconciliation=true`。
- `marker_only_external_latch_status` → `MarkerOnly` + `marker_external_latch_state_present=true` + `state_view` 存在（与实施报告 §3.10 的“业务事件存在时降为 Partial”一致）。

---

## 3. Journal 顺序与事务关联证据

实现位置：`src/core_replay.cpp:358-606,608-741`；格式层 `src/journal_format.cpp:85-115,206-266`；Scanner `src/journal_scan.cpp:118-193`。

| 检查项 | 证据 | 结论 |
|---|---|---|
| Journal Record Sequence | 格式层要求 Batch 内 `record.sequence == first+i`（`journal_format.cpp:97-107`）；Batch boundary first/last 由 `previous_last` 推导并与 header 值核对（`:110-115,263-264`）；Scan 与 Replay 均复核 | PASS |
| Journal Batch Sequence | Replay 要求首 Batch=1 且 `previous_last=0`，后续 batch=prev+1 且 `previous_last=prev.last`（`core_replay.cpp:709-725`）；Scanner 同样分类 gap/duplicate/conflict（`journal_scan.cpp:26-38,171-182`） | PASS |
| 业务 event_seq | 从 `marker.initial_event_seq`（必须 1）严格 +1；`< expected` → `DuplicateEvent`，`> expected` → `SequenceGap`（`:401-412`）；Decision 后 `expected=decision.event_seq+1`（`:477`） | PASS |
| Input Batch Boundary | 每个 Batch 必须单记录（`:594-604`）；Decision 必须匹配 `event_seq + input_batch + input_last_sequence`（`:435-453`）；单记录下 `boundary.first==boundary.last` 由格式层保证 | PASS |
| TxDecision 关联 | 先校验关联字段，再执行 step；orphan Decision → `DecisionAssociation`；Input 后无 Decision 又遇下一 Input → `DecisionMissing`（`:381-385,423-453`） | PASS |
| 单记录 Input Batch | 所有多记录 Batch 拒绝：含 Marker → `MarkerLayout`，否则 `UnsupportedLayout`（`:594-604`）；测试 `CORE_REPLAY_multi_record_input_batch_rejected` | PASS |
| 同一事件只应用一次 | event_seq 严格递增；pending 只允许一个；Decision 后立即清空 pending；重复 Input/Decision 均失败（`:381-385,401-405,423-426`） | PASS |
| Journal 原始顺序 | 不按 LogicalTime 排序；直接按 Batch/Record 顺序循环并 `core_->step(input.event,input.logical_time)`（`:675-732,456`）；`CORE_REPLAY_logical_time_preserved_over_journal_order` 覆盖时间回退 | PASS |
| 不利用裸 sequence 猜测身份 | 关联使用 `event_seq + input_batch + input_last_sequence`，不假设 `record_seq==2*event_seq` 等 | PASS |
| 错误 Batch/Epoch 关联 | Batch writer journal/epoch 必须匹配 Header（`:696-708`）；Decision 的 `input_batch/last_sequence` 必须匹配 pending（`:441-453`） | PASS |

独立探针覆盖的跨事件/跨 Batch 反例：

- `decision_wrong_event_seq` → `Failed/DecisionAssociation`（字段 `decision.event_seq`）。
- `decision_wrong_order_serial` / `decision_wrong_order_presence` → `Failed/DecisionMismatch`（`result.order` / `result.order.present`）。
- `decision_wrong_cancel_serial` → `Failed/DecisionMismatch`（`result.cancel`）。
- `input_only_then_next_input_fails` → `Failed/DecisionMissing`（不会把第一个 Input-only 静默丢弃或把第二个 Input 当成同一事务）。
- `duplicate_decision_after_verified` → `Failed/DecisionAssociation`（重复 Decision 不会二次应用）。
- `partial_success_then_conflict` → event 1 已验证、event 2 Decision 冲突 → `Failed/DecisionMismatch`，`state_view=null`，仅保留 `decision_verified=1` 前缀计数。

---

## 4. Decision / Digest 逐字段核验

### 4.1 StepResult 全字段

`StepResult` 字段定义：`include/p03/core.hpp:66-75`。
`compare_step_result` 逐项比较：`error`、`applied`、`admission`、`command`、`core_sequence`、`ingress_sequence`、`order`（存在性+值）、`cancel`（存在性+值）（`core_replay.cpp:53-109`）。没有只比较部分字段却宣称匹配的路径；`admission` 也参与比较，因此 Reject/Blocked/NotImplemented 不会被过滤。

现有正式测试引用：

- `CORE_REPLAY_decision_field_mismatch`（`core_sequence` 差一 → `DecisionMismatch`，字段 `result.core_sequence`，`state_view=null`）。
- `CORE_REPLAY_reject_blocked_notimplemented`（4 事件，含 InvalidInput Reject、Kill、SendOrder NotImplemented；`Complete`，`ingress=4`，canonical 与独立 CoreLoop 一致）。
- `CORE_REPLAY_all_16_business_events`（16 类事件 + 每事件 Digest → `Complete`，`applied_steps=16`，`digest_verified=16`，canonical 一致）。

独立探针逐字段反例（全部 `Failed/DecisionMismatch`，并核对诊断首字段）：

| 反例 | 期望字段 | 实际 |
|---|---|---|
| error 改变 | `result.error` | PASS |
| applied 翻转 | `result.applied` | PASS |
| admission 改变 | `result.admission` | PASS |
| command serial 改变 | `result.command` | PASS |
| ingress_sequence 改变 | `result.ingress_sequence` | PASS |
| order serial 改变 / order 清除 | `result.order` / `result.order.present` | PASS |
| cancel serial 改变 | `result.cancel` | PASS |

### 4.2 StateDigest 全字段

`process_digest`（`core_replay.cpp:482-559`）逐项核验：

| 字段 | 核验 | 结论 |
|---|---|---|
| `through_event_seq` | 必须等于当前 `last_verified_event_seq_`；等于上次 digest → `DuplicateRecord`；否则 `DigestCoverageGap`（`:506-516`） | PASS |
| `core_sequence` | 必须等于最近一次 `StepResult.core_sequence`（`:526-530`）；不是 CoreLoop 累计 `sequence_` | PASS |
| `canonical_size` | 必须等于重放 `canonical_state().size()`（`:531-535`） | PASS |
| `canonical_crc32` | 必须等于重放 canonical CRC32（`:536-540`） | PASS |
| `config_digest` | 必须等于 Marker config 重算值（`:541-545`） | PASS |
| `trading_day` | 必须等于 `config.anchor.day`（`:546-550`） | PASS |
| `anchor_epoch` | 必须等于 `config.anchor.epoch`（`:551-555`） | PASS |

独立探针逐字段反例（全部 `Failed/DigestMismatch`，并核对诊断首字段）：`digest.trading_day`、`digest.anchor_epoch`、`digest.canonical_size`、`digest.config_digest`、`digest.core_sequence`、`digest.canonical_crc32` 均 PASS。`digest_duplicate_same_through` → `Failed/DuplicateRecord`。

Digest 缺失语义：`digest_verified` 只在成功核验时递增；`digest_records==0` 时 `digest_absent=true`、`digest_coverage_complete=false`（有已应用事件时），不会把缺失当作已验证。`CORE_REPLAY_digest_missing_coverage` 明确断言 `digest_verified=0`、`reservation_id_unverified=true`。`DigestPolicy::RequireForEveryEvent` 的默认路径由 `CORE_REPLAY_digest_policy_require_for_every_event` 覆盖（缺失 → `Failed/DigestCoverageGap`；全覆盖 → `Complete`）。但存在 P2-1 的 opt-in 边界（见 §10）。

---

## 5. Input-only 与 TailIncomplete 行为

实现：`core_replay.cpp:743-811`；测试：`tests/core_replay_tests.cpp:764-844`；独立探针补充。

### 5.1 默认 `EvidenceStrict`

- 完整尾部 TxInput 无 Decision：不调用 step；`status=Partial`；`input_only_tail=true`、`decision_missing=true`、`input_only_applied=false`、`input_may_be_unstepped_or_stepped=true`、`decisions_complete=false`；`unverified_event_range={N,N}`；`state_view` 只到最后一个 Decision-verified 事件（`last_event_seq=N-1`，canonical 等于前缀期望）。
- 证据：`CORE_REPLAY_input_only_tail_strict`（`applied_steps=1`、`decision_verified=1`、`last_verified=1`、`last_applied=1`、`unverified={2,2}`、canonical 为仅 event1）；独立探针 `truncated_decision_after_input_only_partial`。
- 不产生 `Complete/Ready/DispatchEligible`；`ReplayResult` 没有 Ready/Dispatch/Certificate 字段。

### 5.2 opt-in `InternalStateReconstruction`

- 仅当 Input 是 verified prefix 中最后一个业务事件（pending 在循环结束时仍存在）时应用一次 step；`input_only_applied=true`、`step_outcome_recorded=false`、`decision_missing=true`、`needs_external_reconciliation=true`；`status=Partial`，绝不 `Complete`。
- 证据：`CORE_REPLAY_input_only_tail_internal_reconstruction`（`applied_steps=2`、`decision_verified=1`、`last_applied=2`、canonical 等于两个事件后的独立期望）；独立探针 `internal_input_only_marked_unverified`。
- 中间 Input-only：`CORE_REPLAY_input_only_mid_journal_failed` → `Failed/DecisionMissing`，`state_view=null`。
- Input-only 后出现 Digest：`CORE_REPLAY_digest_without_decision` → `Failed/DigestWithoutDecision`。
- 多个尾部 Input-only：第二个 Input 到达时 pending 非空 → `Failed/DecisionMissing`（不是静默应用；与实施报告 §5 一致；契约矩阵 #33 写作 `DecisionGap`，见 P3-4）。

### 5.3 TailIncomplete

- Scanner 只在 `JournalFormatError::Truncated` 时给出 `TailIncomplete`，`complete_bytes` 指向截断 Batch 起点，`r2_eligible=true`（`journal_scan.cpp:144-154`）。
- Replay 只用 `complete_bytes` 内的完整 Batch；保留 `scanned_bytes/tail/first_failure`；`tail_incomplete=true`、`tail_may_contain_decision=true`；`status=Partial`，不会 `Complete`（`core_replay.cpp:740,743-811`）。
- 证据：`CORE_REPLAY_tail_incomplete_partial`（截断最后 8 字节；`decision_verified=2`、`complete_bytes<scanned_bytes`、`state_view` 存在）；独立探针 `truncated_decision_after_input_only_partial`（截断 Decision 批，verified prefix 到 Input，pending Input 被标记为 Input-only，`state_view` 只到 event1）。
- 不静默修复、不自动截断、不把部分 Decision 当成已解析。

### 5.4 合法 Input-only 是否被直接丢弃且未标记

否。默认模式不应用但显式标记；内部模式应用但显式标记 `input_only_applied`/`step_outcome_recorded=false`/`digest_coverage_gap`（如适用）。不存在“丢弃且无标记”的路径。

---

## 6. 恢复状态隔离证据

| 隔离要求 | 证据 | 结论 |
|---|---|---|
| 独立 CoreLoop | `process_marker` 用 `std::make_unique<CoreLoop>(marker.config)` 新建（`core_replay.cpp:330-335`）；ReplaySession 独占 `core_`（`:146`），成功后 move 给 `ReplayStateView`（`:800-810,911-921`） | PASS |
| 不修改生产 CoreLoop | API 不接收 `CoreLoop&`/`CoreState&`；无 attach/restore/merge；`ReplayStateView::state()/config()/scope()` 全为 `const`（`core_replay.hpp:150-176`） | PASS |
| 不发送真实订单 | 源码审计：无 Send/CTP/socket/LocalAdapter/Dispatch 调用；唯一 Win32 调用为 `CreateFileW(..., GENERIC_READ, ...)`（`core_replay.cpp:833-836`） | PASS |
| 不执行真实撤单 | `RequestCancel` 仅经隔离 CoreLoop 内部 OMS 处理；无 adapter 调用 | PASS |
| 不清除 Kill/Latch | 不接触生产 latch；Marker 的 recovery/loss/latch 只记录为外部事实，不注入、不宣称 Complete（有业务事件时 Partial） | PASS（设计边界：不重建 latch；R3 前必须对账） |
| 不覆盖 AuditIncomplete | 不引用 recovery_facts/Audit 状态，无写路径 | PASS |
| 不生成 RecoveryCertificate | `ReplayResult` 无证书字段/类型；`certificate_generated` 恒 false（`core_replay.hpp:200`） | PASS |
| 不开启 DispatchGate | 无 gate 对象/字段；`dispatch_gate_touched` 恒 false（`:201`）；结果无 Ready/DispatchEligible | PASS |
| 不修改 Journal 文件 | 文件只读句柄；`replay_journal_bytes` 纯内存；无 WriteFile/Flush/Delete/Move | PASS |
| 不创建 Snapshot | 无 Snapshot 类型/调用；`canonical_state` 注释明确不是 Snapshot（`core.cpp:481-482`） | PASS |
| 失败后状态不可误用 | `fail()`/`resource_failure()` 均 `state_view.reset()`、`diagnostic_only=true`（`core_replay.cpp:186-212`）；`CORE_REPLAY_failure_does_not_pollute_production_state` 断言独立生产 CoreLoop canonical 前后不变；独立探针 `partial_success_then_conflict` 断言 `state_view=null` | PASS |
| ReplayResult 对 CoreState 的访问/生命周期 | `ReplayStateView` 独占 `CoreLoop`，只读引用；`canonical_state()` 返回视图内 `std::string` 的 `string_view`；`ReplayResult` move-only，`state_view` 为 `unique_ptr`；无拷贝/可变句柄 | PASS |
| `external_effects` 等标志 | 从未被置 true；源码审计 | PASS |

对外部副作用的零发送证明是结构性证明（无发送 API/链接），不是运行时计数器；这与现有测试 `CORE_REPLAY_zero_external_send_and_no_dispatch_eligibility` 一致。

---

## 7. 异常与资源安全

| 场景 | 实现 | 结论 |
|---|---|---|
| 解码失败（schema/record/event/长度/枚举/trailing） | Codec 返回错误 → `map_codec_error` → `Failed`（`core_replay.cpp:214-238,390-395,427-432,493-498`）；`r.finish()` 拒绝 trailing（`business_journal_codec.cpp:120-122`） | PASS |
| 错误/未知 schema | 外层 `record.schema_version != 1` → `UnsupportedSchema`（`:565-570`）；内层 schema 不符 → `UnsupportedSchemaVersion`（codec） | PASS（未知外层 record type 由 Scanner 归为 Corrupt/JournalScan，fail-closed） |
| 事件长度溢出 | Journal 格式检查 `first+records-1` 溢出（`journal_format.cpp:93-95`）；Codec Reader 全程 `remaining()` 边界；payload 上限 1MB、batch 上限 16MB | PASS |
| allocation failure | `run()` 捕获 `bad_alloc/length_error` → `ResourceFailure`，重置 `state_view`（`core_replay.cpp:115-134,205-212`）；`read_journal_file` resize 捕获 → AllocationFailure（`:858-868`）；测试 `CORE_REPLAY_allocation_failure`；独立 ASan 探针无报告 | PASS（注入只覆盖 execute 起点；见 P3-6） |
| journal file size limit | 读取前检查 `file_bytes > max_file_bytes`（`:849-854`）；Scanner 再次检查（`journal_scan.cpp:121-125`） | PASS |
| truncated payload | 外层截断 → Scanner `TailIncomplete`；业务 payload 截断 → Codec `TruncatedPayload` → `UnsupportedSchema`；均 fail-closed | PASS |
| event_seq gap/duplicate | `SequenceGap/DuplicateEvent`（`:401-412`）；测试覆盖 | PASS |
| Decision conflict | 关联/字段不一致 → `DecisionAssociation/DecisionMismatch`；重复 Decision → orphan；测试+探针覆盖 | PASS |
| Digest conflict | 重复 through → `DuplicateRecord`；字段差 → `DigestMismatch`；测试+探针覆盖 | PASS |
| marker config mismatch | `MarkerConfig/ConfigMismatch`；测试+探针覆盖 | PASS |
| 部分应用后失败 | `state_view=null`、`diagnostic_only=true`；仅保留前缀计数；探针 `partial_success_then_conflict` | PASS |
| 资源释放 | RAII（unique_ptr/vector/string）；session 销毁释放 CoreLoop；无手工资源 | PASS |
| 无界缓存/额外线程 | 无线程；诊断固定 16；pending 最多 1；CoreState 受 `CoreConfig::capacity`；解码受格式/Codec 上限；文件读取有界 | PASS |

补充：`CoreLoop::step` 内部对 bad_alloc/overflow 有 fail-closed 处理（`core.cpp:229-235`）；Replay 的 step 外层只把异常分类为 `StepException`，不会重试。`ReplaySession` 析构自动释放部分状态。

---

## 8. 独立反例（本轮实测）

正式测试 43 项全部重跑通过；以下 16 类反例由临时独立探针（未修改正式项目测试）复核，输出见 `evidence-local/.../replay-probe.log`：

1. 正常完整单事件：`CORE_REPLAY_single_transaction_complete` + 探针基础用例 → PASS。
2. 正常完整多事件：`CORE_REPLAY_multi_transaction_complete` → PASS。
3. 顺序与 LogicalTime 不一致：`CORE_REPLAY_logical_time_preserved_over_journal_order`（时间回退产生 OutOfOrderTime，canonical 一致）→ PASS。
4. 完整 Input-only：严格/内部两种模式 → PASS。
5. TailIncomplete：`CORE_REPLAY_tail_incomplete_partial` + 截断 Decision 探针 → PASS。
6. 错误 Decision input_batch：`CORE_REPLAY_decision_wrong_input_batch` → `DecisionAssociation`，字段 `decision.input_batch` → PASS。
7. 错误 input_last_sequence：`CORE_REPLAY_decision_wrong_input_last_sequence` → PASS。
8. event_seq duplicate/gap：`CORE_REPLAY_event_seq_duplicate/gap` → PASS。
9. wrong config digest：探针 `digest_wrong_config_digest`（StateDigest 字段）→ `DigestMismatch/digest.config_digest` → PASS；Marker config 字节 CRC 损坏 → `CORE_REPLAY_marker_config_crc_corrupted` → `MarkerConfig` → PASS。
10. wrong initial CRC：探针 `marker_wrong_initial_crc` → `MarkerConfig/marker.initial_canonical_crc32`，`state_view=null` → PASS。
11. wrong Digest core_sequence：`CORE_REPLAY_digest_core_sequence_semantics` + 探针 → PASS。
12. wrong canonical CRC/size/trading_day/anchor_epoch：探针逐项 → `DigestMismatch` + 首字段正确 → PASS。
13. Decision 全字段不一致：探针逐字段（error/applied/admission/command/ingress/order/cancel）→ PASS。
14. 部分状态成功后冲突：探针 `partial_success_then_conflict` → `Failed`，`state_view=null`，仅保留 `decision_verified=1` → PASS。
15. 重放后外部发送次数为零：源码/链接审计无发送路径；结果标志恒 false；测试 `CORE_REPLAY_zero_external_send_and_no_dispatch_eligibility` → PASS。
16. 失败结果无可接管生产状态：`state_view=null`、`diagnostic_only=true`；生产 CoreLoop canonical 不变 → PASS。

另：`duplicate_decision_after_verified`、`digest_duplicate_same_through`、`marker_only_external_latch_status` 也通过。

---

## 9. Debug / Release / ASan 验证矩阵

全部为本轮重新执行，未使用旧日志。原始日志与退出码位于 `project03/evidence-local/2026-12-07-m1d-r2b3b-acceptance/`。

| 配置 | 构建 | 全量 CTest | 专项 | 结果 |
|---|---|---|---|---|
| Debug（fresh `%TEMP%`，VS17 x64） | exit 0；0 compiler warnings/errors | exit 0；**695/695 PASS** | Replay **43/43**；聚焦 **240/240**；Worker death **2/2** | PASS |
| Release（fresh `%TEMP%`） | exit 0；0 compiler warnings/errors | exit 0；**695/695 PASS** | 聚焦 **240/240** | PASS |
| MSVC ASan（fresh `%TEMP%`，RelWithDebInfo + `/fsanitize=address /Zi`） | exit 0；0 compiler warnings/errors | exit 0；**695/695 PASS**；无 ASan 报告 | 聚焦 **240/240**；无 ASan 报告 | PASS |

聚焦 240 项覆盖：`CORE_REPLAY`、`JOURNAL_COORDINATOR`、`BUSINESS_CODEC`、`JOURNAL_SCAN`、`JOURNAL_WORKER`（含 C3-D/E2/E4 相关）、`JOURNAL_ADMISSION`、`JOURNAL_C2D`、`ADMISSION_*`、`QUEUE_*`、`WORKER_LIFECYCLE`。仓库中没有以 `E3`/`C1` 命名的独立测试；C3-E3 对应的崩溃/故障窗口由 `JOURNAL_WORKER_d3_*`、`JOURNAL_C2D_*` 与 `JOURNAL_WORKER_crash_*` 承载，C1/C2/C3 其余组件由 `JOURNAL_FORMAT/WRITER/FILE/COMMIT/WORKER/COORDINATOR` 等真实套件承载；完整 695 项全量执行覆盖其余套件。

编译告警说明：

- `p03_core`、`p03_persistence`、`p03_persistence_test` 显式使用 `/W4 /WX`；`p03_tests` 通过 `p03_core` 的 PUBLIC 选项继承 `WarningLevel=Level4` + `TreatWarningAsError=true`（已核对 Debug/Release 的 `p03_tests.vcxproj`）。本轮 0 条 `warning C`/`error C`。
- MSB8029 是 MSBuild 对“输出目录在 TEMP 下”的信息性警告；LNK4300 是 ASan 元数据导致 `/INCREMENTAL` 被忽略的信息性警告；均非代码告警。
- TSan 未执行：环境无 Clang/TSan，MSVC 无 TSan；未用历史结果替代。

独立探针也分别在 Debug 与 ASan 下运行：`FAILURES=0`，ASan 无报告。

---

## 10. 缺陷分级

### P0（0）

无。

### P1（0）

无。

### P2（2，非阻断但需处置/书面接受）

**P2-1 · `DigestPolicy::RequireForEveryEvent` 对已应用 Input-only 未 fail-closed。**

- 最小复现（独立探针 `require_every_event_internal_input_only`）：
  - Mode `InternalStateReconstruction`，`DigestPolicy::RequireForEveryEvent`；
  - events `{ReferenceMark, SubmitOrder}`，仅省略 event 2 的 Decision，event 1 有 Digest；
  - 实际：`status=Partial`、`applied_steps=2`、`digest_verified=1`、`digest_coverage_gap=true`、`input_only_applied=true`；
  - 报告 §6.2/`core_replay.hpp:30` 的语义是“每个已应用事件必须有 Digest；缺失 → `DigestCoverageGap` Failed”。
- 影响：调用方显式要求严格 Digest 覆盖时，opt-in 内部重建路径把“缺失”降级为 `Partial` 而非 `Failed`。它仍明确标记 `input_only_applied` 与 `digest_coverage_gap`，不产生 `Complete/Ready/DispatchEligible`，无外部副作用，因此不是 P1；但严格策略未被兑现。
- 处置建议（本轮不修复）：要么在 `finalize` 应用 Input-only 后按策略返回 `DigestCoverageGap Failed`；要么在头文件/契约中明确“Input-only 事件不参与 RequireForEveryEvent，保持 Partial”，并同步报告。封板前必须二选一。

**P2-2 · CRC32 不提供真实性认证（已知设计边界）。**

- Marker config、initial canonical state、StateDigest、Journal header/batch 均以 CRC32 做完整性校验，不是密码学认证。若对手能同时重写 config 字节、尾部 config CRC 和 `initial_canonical_crc32`（或复制一份内部自洽的日志），且调用方没有用 `expected_config`/`expected_identity`/`expected_run_id` 钉住，Replay 会把它当作历史文件事实接受。
- 影响：不违反“只根据文件证据重建内部状态”的定位，也不产生外部副作用；但 R3 不能把未钉住的 `ReplayResult` 当作外部真实性证明。B3B 实施报告已把 CRC 非密码学列为 P2。
- 处置：B3B 可接受为已知边界；R3 契约必须强制使用可信的 `expected_identity`/`expected_config`/`expected_run_id`（或未来签名），否则不得据此声称外部恢复。

### P3（非阻断，建议封板前修订文档/后续阶段处理）

1. **`coverage.decisions_complete` 的空真值**：Marker-only 时 `applied_steps=0/decision_verified=0`，`decisions_complete=true`（`core_replay.cpp:777`）；TailIncomplete 但无 pending 时也为 true。`status` 已区分 `MarkerOnly/Partial`，但布尔字段可能被单独误读。建议在 R3 前明确其定义为“已验证前缀内所有已发现 Input 都有 Decision”，或改为 false。
2. **报告 §7 “`needs_external_reconciliation` 恒为 true”不精确**：`finalize` 未执行时（`Failed`/`EmptyJournal`）其为 false；`Failed` 有 `diagnostic_only=true` 且 `state_view=null`，不构成恢复误用，但报告措辞需修正。
3. **Marker `config_digest` 是派生值**：线格式只存 config 字节的尾部 CRC；decoder 把该 CRC 填入 `marker.config_digest`（`business_journal_codec.cpp:680-686`），因此 Replay 的 `recomputed == marker.config_digest` 检查是冗余的，不是独立持久化字段。config 字节 CRC 仍被严格校验，`expected_config` 可外部钉住；StateDigest 的 `config_digest` 是独立字段并已逐项比较。报告 §3.7 的“config digest”应注明此边界。
4. **契约文档小不一致**：R2-B3A §3.3 写 EvidenceStrict 的 `last_applied_event_seq < last_verified_event_seq`，实现/报告为相等（未应用 Input-only）；契约矩阵 #33 期望 `DecisionGap`，实现返回 `DecisionMissing`（报告 P3 已承认 `DecisionGap` 保留）。不影响 fail-closed。
5. **异常分类**：`CoreLoop` 构造/step 的 bad_alloc 在内层 `catch(std::exception)` 中被分类为 `MarkerConfig`/`StepException`，而非 `ResourceFailure`；其余分配失败由外层映射为 `ResourceFailure`。无状态泄漏，仅是分类精度。
6. **测试注入边界**：allocation seam 只在 `execute` 起点注入一次；mid-replay bad_alloc 由外层 catch 结构性 fail-closed，但未被实际注入；无 fuzz/soak；TSan 不可用。建议后续增加受控分配失败注入。
7. **Git 证据绑定**：B3B 工件未 commit（见 §1）。正式封板需要 commit/tag 审查过的 SHA256 集；本轮的“只读、不 commit”不改变这一事实。

---

## 11. 是否具备 B3B 正式封板条件

**技术行为：满足封板标准（无 P0/P1）。**
**正式封板：CONDITIONAL**，条件如下：

1. 处置 P2-1：修复 `RequireForEveryEvent` 对已应用 Input-only 的行为，或在契约/头文件/报告中书面声明该 opt-in 组合的例外并保持 `Partial`。二者必须与报告一致。
2. 修订 P3-2/P3-3 的报告措辞（`needs_external_reconciliation` 非恒真、Marker config_digest 派生），避免证据夸大；并在 R3 前以可信 `expected_identity`/`expected_config`/`expected_run_id` 关闭 P2-2 的真实性边界。
3. 把 §1 的 SHA256 集 commit/tag 到 Git；当前工作区工件 untracked，不能仅凭 HEAD==origin/main 宣称可追溯封板。
4. 保留 P3-1/P3-4/P3-5/P3-6/P3-7 为已知非阻断项，进入 R3 前复核。

在这些条件关闭/书面接受后，R2-B3B 可正式封板。

---

## 12. 是否具备规划 R2-B4 的条件

**具备“规划”条件，但不具备自动进入实施/封板的条件。**

- 默认 `EvidenceStrict` 路径的 Marker/Config、Journal 顺序、Decision/Digest 全字段、Input-only/TailIncomplete、隔离、异常/资源安全均已独立复核通过；43 项专项与 695 项全量在三配置下通过。
- R2-B4 规划必须以本报告的 P2-1 处置、P2-2 书面接受（并在 R3 前以可信 `expected_identity`/`expected_config`/`expected_run_id` 钉住）为前提，并继续保持：不产生 Ready/DispatchEligible/RecoveryCertificate，不覆盖生产 CoreLoop，不发送/撤单，不修改 Journal，不进入 R3/R4。
- 本轮按授权暂停，不进入 R2-B4/R3/R4，不 commit/push/reset/clean。

---

## 最高标准复核

Replay Engine 当前只提供：由 Marker 历史 `CoreConfig` 构造的隔离内部 CoreState、按 Journal 原始 Batch/Record 顺序重放的已验证事务前缀、逐字段 Decision/Digest 覆盖证据、以及显式的 Input-only/TailIncomplete/外部对账不确定性。它没有把“能调用 `CoreLoop::step`”转化为 Ready/发送资格；Failed 不暴露状态，Partial 明确标记未验证项。P2-1 是严格策略在 opt-in Input-only 边界上的降级，P2-2 是 CRC32 非认证的已知边界；两者都不构成对外部恢复的虚假声明，但应在封板前处置/书面接受。

**独立验收结论：CONDITIONAL PASS。**
