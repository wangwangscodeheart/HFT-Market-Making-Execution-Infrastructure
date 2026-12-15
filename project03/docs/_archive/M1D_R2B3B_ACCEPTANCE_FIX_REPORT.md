# M1D-R2B3B · Replay Engine 独立验收遗留问题最小修复报告

日期：2026-12-07
任务编号：`M1D-R2B3B-ACCEPTANCE-FIX`
仓库：`D:\HFT Market Making & Execution Infrastructure`
范围：仅修复 P2-1 `DigestCoverageGap` 强制语义、必要的状态安全边界、P2-2 证明边界表述与 P3 契约精确化。未重设计 Replay Engine，未进入 R2-B4/R3/R4，未实现 RecoveryCertificate、JournaledDispatchGate 或真实 CTP 发送；未 commit/push/reset/clean。

**结论：CONDITIONAL PASS。**

P2-1 的实现缺陷已修复并由红绿测试、全量回归和独立探针复核；无新 P0/P1。CONDITIONAL 的原因是正式封板仍要求把本轮审查过的确切字节集 commit/tag，而本轮按授权禁止 commit/push；同时 P2-2（CRC32 非密码学认证）作为已知边界保留，R3 前必须用可信的 `expected_identity`/`expected_config`/`expected_run_id`（或未来签名）钉住。

---

## 1. 实际 Git 状态

| 项 | 值 |
|---|---|
| 分支 | `main` |
| HEAD | `104fb5e6c00234ef8901235a72896035804a2c77` |
| origin/main | 同一 commit |
| tracked 修改（本轮未产生） | `project03/CMakeLists.txt`、`project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`、`project03/tests/journal_worker_tests.cpp` |
| 本轮修改的未跟踪既有文件 | `project03/include/p03/core_replay.hpp`、`project03/src/core_replay.cpp`、`project03/tests/core_replay_tests.cpp`、`project03/docs/M1D_R2B3B_REPLAY_ENGINE_REPORT.md`、`project03/docs/M1D_R2B3A_REPLAY_CONTRACT.md` |
| 本轮新增 | `project03/docs/M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md`、`project03/evidence-local/2026-12-07-m1d-r2b3b-acceptance-fix/` |
| 未修改 | Journal 线格式、Business Journal Codec、JournalCoordinator、CoreLoop、C1/C2/C3 基础设施、R1 Scanner、OMS/Risk/Funds、V1.1、ADR001–010、CMake |

证据完整性事实：R2-B3B 工件仍未 commit；HEAD==origin/main 只说明基线未变，不代表本轮修复字节已进入 Git 历史。正式封板必须 commit/tag 本轮 `source-hashes-after.txt` 的确切字节集。

最终源码 SHA256：

```text
68BFE62952429382C5248156B50AA3E2C8B777F22F27000A4FD5D6E48F4BFD54  project03\include\p03\core_replay.hpp
B13BF9EF7D0515DC2BAF355612DD80EA0BA8E0C5CBD51F9CCF55CF320135F45B  project03\src\core_replay.cpp
A693747D66F68619EC59B5DE73BCF05F62F12FEEC8323F85EFBB55159FC5C631  project03\tests\core_replay_tests.cpp
3A16FF5D3293AE9C3AD490AE962EB63A901BEBCB55B87579C878484083DA9713  project03\CMakeLists.txt
A46E7E959ADA5D84268EE631C8D83F2E7AC62BDAEFE9B92D57CFF9BF868CCA45  project03\docs\M1D_R2B3B_REPLAY_ENGINE_REPORT.md
11384EBF5134ADB95FB7A95474ED0D8685802BF1F729E40B99FC641780DDFD46  project03\docs\M1D_R2B3A_REPLAY_CONTRACT.md
```

`CMakeLists.txt` 的 SHA256 与修复前完全相同，说明本轮没有修改构建目标。

---

## 2. DigestCoverageGap 的真实根因

独立验收的复现场景：

- `DigestPolicy::RequireForEveryEvent`；
- `ReplayMode::InternalStateReconstruction`；
- 事件 1 有 Decision + StateDigest；
- 事件 2 是最后一个业务事件，只有 Input、没有 Decision；
- opt-in 允许对事件 2 做一次内部确定性重建；
- 事件 2 没有、也不可能有 StateDigest。

修复前的实际结果：`Partial`、`applied_steps=2`、`digest_verified=1`、`digest_coverage_gap=true`、`input_only_applied=true`、`state_view` 存在。

根因在 `ReplaySession::finalize` 的检查顺序：

1. `finalize` 先调用 `require_digest_before_advancing(0, 0, expected_event_seq_)`。此时 `last_verified_event_seq_ == last_digest_event_seq_ == 1`，检查通过。
2. 随后才对最后一个 Input-only 执行 opt-in `step`，把 `applied_steps` 从 1 增加到 2。
3. 追加应用后没有再次执行强制 Digest 覆盖检查；而该事件不可能有 Digest，因为 `process_digest` 在存在 pending Decision 时会先返回 `DigestWithoutDecision`。
4. `digest_coverage_complete` 和 `digest_coverage_gap` 由 `applied_steps` 与 `digest_verified` 重算，正确得到 `digest_coverage_gap=true`；但状态选择仍把 `input_only` 放入 `Partial` 分支，未把强制策略的硬失败作为最终判定。
5. 因此，`Partial` 分支掩盖了 `RequireForEveryEvent` 的强制失败，违反正式契约“每个已应用事件必须有 Digest；缺失 → `DigestCoverageGap` Failed”。

独立验收的探针在修复前记录：

```text
status=Partial failure=None applied_steps=2 digest_verified=1
digest_coverage_gap=1 input_only_applied=1
```

修复后的同一探针记录：

```text
status=Failed failure=DigestCoverageGap d0=digest.coverage
applied_steps=2 digest_verified=1 gap=1 input_only_applied=1
```

---

## 3. 最小修改清单

### 3.1 `project03/src/core_replay.cpp`

1. `finalize` 在 opt-in 应用尾部 Input-only 并重算证据计数之后，增加强制检查：

   - 条件：`DigestPolicy::RequireForEveryEvent` 且 `input_only_applied` 且 `digest_verified < applied_steps`；
   - 动作：`fail(ReplayFailure::DigestCoverageGap, ...)`；
   - 诊断记录：`event_seq = pending input event_seq`、`journal_batch = pending input batch`、`journal_record_seq = pending input last_sequence`、`field = "digest.coverage"`、`recorded = applied event_seq`、`replayed = last_digest_event_seq_`、`detail = "input_only_applied"`；
   - `fail` 设置 `Failed`、`diagnostic_only=true`、`state_view=nullptr`，且不覆盖已计算的 `applied_steps` / `digest_verified` / `digest_coverage_gap` / `unverified_event_range`；
   - 不写入、不补齐、不伪造任何 Digest；只使用 Journal 中实际存在的 Digest 记录，缺失就是缺失。

2. 在既有 `require_digest_before_advancing` 的 `DigestCoverageGap` 失败点设置 `uncertainty.digest_coverage_gap=true`，使提前停止的强制覆盖失败也携带真实缺口标志。

3. `coverage.decisions_complete` 从 `!input_only` 改为精确等式：

   ```cpp
   decision_verified == input_records
   ```

   在可达路径上行为等价，但定义变为“verified prefix 内所有已发现 Input 都有 verified Decision”，并明确 MarkerOnly 的空真值。

4. 增加 P3 注释：Marker `config_digest` 的派生属性、`StateDigest.core_sequence` 的正式定义、状态优先级说明。

### 3.2 `project03/include/p03/core_replay.hpp`

仅注释精确化，无 API/ABI 变更：

- `RequireForEveryEvent` 明确包含 opt-in 已应用的尾部 Input-only；
- `Partial` 只覆盖未应用 Input-only / TailIncomplete / 非强制策略的 Digest 缺口；`Failed` 明确包含强制 Digest 缺口；
- `decisions_complete` 的空真值定义；
- `needs_external_reconciliation` 仅在进入 `finalize` 后为 true；
- `expected_identity` / `expected_config` / `expected_run_id` 的可选钉扎含义与 CRC32 证明边界；
- `journal_identity` 是文件声明事实，不是外部认证。

### 3.3 `project03/tests/core_replay_tests.cpp`

新增 5 个确定性测试，未修改任何既有断言：

- `CORE_REPLAY_digest_require_internal_input_only_failed`
- `CORE_REPLAY_digest_require_internal_input_only_no_digest_failed`
- `CORE_REPLAY_digest_require_strict_input_only_not_applied_partial`
- `CORE_REPLAY_tail_incomplete_digest_gap_failed_priority`
- `CORE_REPLAY_decisions_complete_marker_only_vacuous`

### 3.4 文档

- `M1D_R2B3B_REPLAY_ENGINE_REPORT.md`：修正 P3 表述（config_digest 派生、needs_external_reconciliation 非恒真、decisions_complete 定义、DecisionGap/DecisionMissing、opt-in strict 行为）。
- `M1D_R2B3A_REPLAY_CONTRACT.md`：修正 EvidenceStrict 的 `last_applied_event_seq == last_verified_event_seq`、矩阵 #33 的实际分类 `DecisionMissing`、opt-in Input-only 在 `RequireForEveryEvent` 下的 `Failed/DigestCoverageGap`。

未修改：Journal Codec、JournalCoordinator、CoreLoop、R1 Scanner、OMS/Risk/Funds、CMake、Journal 线格式；未新增线程、后台任务、无界缓存或发送路径。

---

## 4. 修复前后状态语义对比

| 场景 | 修复前 | 修复后 |
|---|---|---|
| `RequireForEveryEvent` + `InternalStateReconstruction` + 尾部 Input-only 被应用 + 前一事件有 Digest | `Partial`；`applied_steps=2`；`digest_verified=1`；`digest_coverage_gap=true`；`state_view` 存在 | `Failed/DigestCoverageGap`；同样保留 `applied_steps=2`、`digest_verified=1`、`digest_coverage_gap=true`、`unverified_event_range={2,2}`；`state_view=nullptr`、`diagnostic_only=true` |
| 同上但完全没有 Digest | `Partial`；`applied_steps=1`；`digest_verified=0`；`digest_absent=true`；`state_view` 存在 | `Failed/DigestCoverageGap`；保留 `applied_steps=1`、`digest_verified=0`、`digest_absent=true`；`state_view=nullptr` |
| `RequireForEveryEvent` + 默认 `EvidenceStrict` + 尾部 Input-only 未应用 + 前序 Digest 完整 | `Partial` | `Partial`（未应用事件不属于“已应用事件”，不触发强制失败） |
| `VerifyWhenPresent` + `InternalStateReconstruction` + 尾部 Input-only 被应用 | `Partial`；`input_only_applied=true` | `Partial`；行为不变 |
| 完整事务 + `RequireForEveryEvent` + 每个事件都有匹配 Digest | `Complete` | `Complete`；行为不变 |
| 完整事务 + `RequireForEveryEvent` + 缺少必需 Digest | `Failed/DigestCoverageGap` | `Failed/DigestCoverageGap`；现在更早设置 `digest_coverage_gap=true`，其余不变 |
| Digest 存在但字段/CRC 不匹配 | `Failed/DigestMismatch` | `Failed/DigestMismatch`；行为不变 |
| Decision 不匹配 / Config / Identity / RunId 不匹配 | `Failed` 且不暴露状态 | `Failed` 且不暴露状态；行为不变 |
| `TailIncomplete` + 已验证前缀缺少必需 Digest | 强制检查可在 `finalize` 前/中返回 `Failed/DigestCoverageGap`；`tail` 事实保留 | `Failed/DigestCoverageGap`，`tail_incomplete`/`tail_may_contain_decision` 保留；`Failed` 不被 `Partial` 覆盖 |
| 已发生 `DecisionMismatch` / `ConfigMismatch` / `IdentityMismatch` 等硬失败 | `fail()` 立即返回 `Failed` | 不变；`Partial` 分支不可能覆盖先生成的 `Failed` |

状态优先级（最终判定）：

1. `EmptyJournal`：只有 Header、无 Marker；不进入 `finalize`。
2. `Failed`：扫描/解码/Marker/Config/Identity/Sequence/Decision/Digest/Resource/Step 任一硬失败；包括强制 Digest 覆盖失败。`fail()` 立即返回，后续 `Partial` 分支不可达。
3. `MarkerOnly`：Marker 已验证且无业务记录（若尾部不完整则为 `Partial`）。
4. `Partial`：未应用 Input-only、TailIncomplete、Marker 外部 latch/loss 事实、非强制策略的 Digest 混合覆盖。
5. `Complete`：所有已发现业务事件均有 verified Decision；无 Input-only、无 TailIncomplete、无 Digest 覆盖缺口、无外部 latch 事实。`Complete` 仍只表示内部重放完整，不是 Ready/Consistent/DispatchEligible。

任何 `Failed` 均满足：`diagnostic_only=true`、`state_view=nullptr`、`external_effects=false`、无发送/派发资格。失败不会暴露可直接接管的可信生产 `CoreState`。

---

## 5. Input-only 各模式的实际结果

| 用例 | 结果 |
|---|---|
| A. Input-only 默认不应用（`EvidenceStrict`） | `Partial`；不调用 step；`input_only_tail=true`、`decision_missing=true`、`input_only_applied=false`；`state_view` 只到最后一个 Decision-verified 事件；`unverified_event_range` 指向尾部事件。证据：`CORE_REPLAY_input_only_tail_strict`。 |
| B. Input-only opt-in，`VerifyWhenPresent` | `Partial`；应用一次 step；`input_only_applied=true`；`step_outcome_recorded=false`；`input_may_be_unstepped_or_stepped=true`；状态包含尾部事件但不产生 Complete/Ready/发送资格。证据：`CORE_REPLAY_input_only_tail_internal_reconstruction`。 |
| C. Input-only opt-in，`RequireForEveryEvent` | `Failed/DigestCoverageGap`；保留 `applied_steps`、`digest_verified`、`digest_coverage_gap`、缺口位置；`state_view=nullptr`；`diagnostic_only=true`。证据：新增测试 1、2。 |
| D. 完整事务，`RequireForEveryEvent`，全覆盖 | `Complete`；`digest_verified == applied_steps`；无 Input-only/TailIncomplete。证据：`CORE_REPLAY_all_16_business_events`、`CORE_REPLAY_digest_policy_require_for_every_event` 的 present 分支。 |
| E. 完整事务，`RequireForEveryEvent`，缺少必需 Digest | `Failed/DigestCoverageGap`；不暴露状态。证据：`CORE_REPLAY_digest_policy_require_for_every_event` 的 missing 分支。 |
| F. Digest 存在但字段或 canonical CRC 不匹配 | `Failed/DigestMismatch`；诊断首字段为具体字段；不暴露状态。证据：`CORE_REPLAY_digest_crc_mismatch`、`CORE_REPLAY_digest_core_sequence_semantics`、独立探针逐字段反例。 |

严格区分：

- 成功重建的内部状态：B（`Partial`，只读 `state_view`；不是外部恢复结论）。
- 缺少 Decision 的重建：A/B（`Partial`）或中间 Input-only（`Failed/DecisionMissing`）。
- Digest 覆盖不足：C/E（`Failed/DigestCoverageGap`）。
- 校验失败：F（`Failed/DigestMismatch`）以及其他 Decision/Config/Identity 硬失败。
- 不允许接管的恢复状态：所有 `Failed`，`state_view=nullptr`。

Input-only opt-in 只产生隔离内部 `CoreLoop` 状态，不产生真实交易发送资格；`ReplayResult` 无 Ready/DispatchEligible/Certificate 字段，`external_effects`/`certificate_generated`/`dispatch_gate_touched` 恒为 false。

---

## 6. 身份钉扎与 CRC32 的证明边界（P2-2）

### 6.1 `expected_identity`

- 比较文件 Header 的 `journal` 与 `created_writer_epoch`。
- 每个 Batch 的 writer journal/epoch 必须与 Header 一致（R1 Scanner 与 Replay 双重检查）。
- 因此 `expected_identity` 能把“文件声明的 journal identity/epoch”钉到调用方期望值，不匹配分别返回 `IdentityMismatch`/`EpochMismatch`。
- 未提供时不拒绝任何结构合法的 Header identity；Replay 只能把 Header identity 当作文件声明事实。
- 它不证明调用方的期望值本身是真实生产者；它只防止接受与期望值不一致的文件。
- 只有 Header、无 Marker 的 `EmptyJournal` 在身份钉扎检查前返回 `EmptyJournal/MissingMarker`，不构造 CoreLoop、不暴露 `state_view`，因此不构成可重放接受路径。

### 6.2 `expected_config`

- 将 Marker 反序列化出的完整 `CoreConfig` 与调用方 `expected_config` 分别用 `encode_business_config` 编码，要求字节完全相等。
- 这钉住 contract、calendar、anchor、risk、strategy、capacity 等完整配置内容，不是只比较 digest。
- 未提供时使用 Marker 的历史 config；Marker config 的 tail CRC 与 initial canonical CRC 仍被校验，但这些是自洽性检查，不是外部来源证明。

### 6.3 `expected_run_id`

- 只比较 `Marker.run_id`；不匹配返回 `IdentityMismatch`。
- Marker 本身不包含 journal identity/writer epoch；运行身份不能由文件独立证明。
- 未提供时不校验 run_id，只在 `ReplayMarkerInfo` 中记录。

### 6.4 三者都未提供时，ReplayResult 能证明什么

只能证明：

- 文件结构、长度、CRC32、Batch/Record/event_seq 顺序自洽；
- Marker 历史 config 能构造隔离 `CoreLoop`，且初始 canonical CRC 匹配；
- 按 Journal 顺序重放时，已核对事件的 `StepResult` 与可选 `StateDigest` 和记录值一致；
- 内部重放是确定性的，且没有外部发送/文件写入。

不能证明：

- 文件来自某个真实进程、账户、交易所或可信来源；
- 文件未被对手重写或伪造；
- 记录中的 Durable/ACK 事实；
- 外部真实状态已恢复；
- Ready/Paused/Consistent/DispatchEligible；
- 旧意图不会被再次发送（Replay 根本不外发）。

### 6.5 CRC32 能检测什么

- 非恶意位翻转、截断、长度/格式/尾标损坏、Batch/Record 序列不一致；
- 记录 payload 与 canonical state 的确定性分歧；
- Decision/Digest 字段与重放结果的差异。
- CRC32 覆盖 Header、Batch header/trailer、Record header、Record payload、Marker config bytes，以及 StateDigest 的 canonical CRC/字段比较。

### 6.6 CRC32 不能证明什么

- 密码学真实性、来源、抗篡改、防伪造、不可否认；
- 对手同时重写 config 字节、尾部 CRC、initial canonical CRC，或复制一份内部自洽的日志时，CRC32 不能阻止接受；
- 外部 run identity、账户/交易所真实性；
- Journal 是否真正 fsync、Durable 或 Owner ACK。

### 6.7 注释/报告核查

- 未发现把内部一致性写成外部真实性的实现注释；实施报告已把 CRC32 非密码学列为 P2。
- 本轮新增头文件注释，明确 `expected_*` 是可选外部钉扎、CRC32 不是认证。
- 未发现错误的身份匹配放行路径：Header identity/epoch、Batch identity/epoch、可选 expected_identity 均按 fail-closed 处理；Marker 无 journal identity 是格式事实，不是放行路径。
- P2-2 保留为已知边界；R3 契约必须强制使用可信 expected identity/config/run_id（或未来签名），否则不得据此声称外部恢复。

---

## 7. P3 表述修正

1. **`decisions_complete` 空真值**：定义为“verified prefix 内所有已发现 Input 都有 verified Decision”；MarkerOnly（0 个 Input）为 true 是空真值，不表示 Journal/外部完整。头文件、实施报告与新增 `CORE_REPLAY_decisions_complete_marker_only_vacuous` 均已明确。
2. **`needs_external_reconciliation` 非恒真**：仅在进入 `finalize` 的 MarkerOnly/Complete/Partial 中为 true；EmptyJournal 与 finalize 前的 Failed 为 false，但这些结果已 `diagnostic_only=true` 且无 `state_view`。实施报告已从“恒为 true”改为精确表述；`external_truth_unverified`/`durable_ack_not_reconstructible` 同此边界。
3. **Marker `config_digest` 派生属性**：线格式只存 config 字节尾部 CRC，decoder 校验后填入 `marker.config_digest`；Replay 的重算比较是同一字节的一致性检查，不是独立认证源。StateDigest 的 `config_digest` 是独立字段并逐项比较。代码注释与实施报告已修正。
4. **`DecisionGap` 与 `DecisionMissing`**：多个尾部 Input-only 的实际失败分类是 `DecisionMissing`（第二个 Input 到达处）；`DecisionGap` 保留为未触发分类。契约矩阵 #33 与实施报告已明确该差异，未为了名称一致而改变 fail-closed 行为。
5. **`Digest.core_sequence` 正式定义**：等于该 `through_event_seq` 对应事件的 `StepResult.core_sequence`，不是 CoreLoop 累计 `sequence_`；代码注释、实施报告与既有测试一致。
6. **证据契约小不一致**：EvidenceStrict 下 `last_applied_event_seq == last_verified_event_seq`（Input-only 未应用），已修正契约文档；不影响运行语义。

---

## 8. 红绿测试与最终回归

### 8.1 红灯（修复前）

新增 5 个测试后，在当前实现上运行：

```text
CORE_REPLAY_digest_require_internal_input_only_failed
  FAIL result.status == ReplayStatus::Failed
CORE_REPLAY_digest_require_internal_input_only_no_digest_failed
  FAIL result.status == ReplayStatus::Failed
CORE_REPLAY_tail_incomplete_digest_gap_failed_priority
  初次夹具截断了 Decision Batch；修正为截断尾部 Input Batch 后，
  该路径已由既有前置强制检查返回 Failed/DigestCoverageGap，
  红灯只剩缺失的 digest_coverage_gap 证据标志。
```

独立验收探针在修复前记录 `status=Partial`、`applied_steps=2`、`digest_verified=1`、`gap=1`、`input_only_applied=1`，与本轮红灯一致。测试夹具修正不是放宽断言，而是确保“TailIncomplete + DigestCoverageGap”场景确实同时成立。

### 8.2 绿灯（最终源码）

| 配置 | 构建 | 全量 CTest | 专项 | 结果 |
|---|---|---|---|---|
| Debug（`project03/build`，VS17 x64） | exit 0；`/W4 /WX`；无 `warning C`/`error C` | exit 0；**700/700 PASS** | Replay **48/48**；聚焦 **245/245** | PASS |
| Release（fresh `%TEMP%`，VS17 x64） | exit 0；`/W4 /WX`；无 `warning C`/`error C` | exit 0；**700/700 PASS** | 聚焦 **245/245** | PASS |
| MSVC ASan（fresh `%TEMP%`，RelWithDebInfo + `/fsanitize=address /Zi`） | exit 0；`/W4 /WX`；无 `warning C`/`error C` | exit 0；**700/700 PASS**；无 ASan 报告 | 聚焦 **245/245**；无 ASan 报告 | PASS |

说明：

- 全量 700 = 修复前 695 + 新增 5；Replay 48 = 修复前 43 + 新增 5。
- 聚焦 245 覆盖 `CORE_REPLAY`、`JOURNAL_COORDINATOR`、`BUSINESS_CODEC`、`JOURNAL_SCAN`、`JOURNAL_WORKER`、`JOURNAL_ADMISSION`、`JOURNAL_C2D`、`ADMISSION_*`、`QUEUE_*`、`WORKER_LIFECYCLE`。
- MSB8029 是 MSBuild 对 TEMP 输出目录的信息性警告；LNK4300 是 ASan 元数据导致 `/INCREMENTAL` 被忽略的信息性警告；均非代码告警。
- TSan 未执行：本环境 `clang` 不在 PATH，无 Clang/TSan 工具链；MSVC 不提供 ThreadSanitizer。如实记录为不可用，未用历史结果替代。
- 独立探针（非正式测试）在修复后的 Debug 库上 `FAILURES=0`，并打印 `status=Failed failure=DigestCoverageGap`、`applied_steps=2`、`digest_verified=1`、`gap=1`、`input_only_applied=1`。

真实命令、退出码、日志和环境位于：

`project03/evidence-local/2026-12-07-m1d-r2b3b-acceptance-fix/`

主要文件：`debug-ctest-red-new-cases.log`、`debug-ctest-red-tail-priority.log`、`debug-replay-focused-final.log`、`debug-focused-suites-final.log`、`debug-ctest-all-final.log`、`release-*.log`、`asan-*.log`、`asan-environment.txt`、`probe-compile-final.log`、`replay-probe-final.log`、`source-hashes-before.txt`、`source-hashes-after.txt`、`tsan-availability.txt`。

---

## 9. 是否出现新 P0/P1

**没有。**

- 未把不完整日志宣称为完整恢复；
- 未重放旧意图产生外部发送；
- 未接受错配 ID/交易日/配置；
- 未忽略或修正 Decision/Digest 分歧；
- 未把不确定状态宣称为 Ready/Consistent/DispatchEligible；
- 未把部分或失败状态泄漏到生产 CoreLoop；
- 未修改 C1/C2/C3 持久化语义或 Journal 线格式；
- 强制 Digest 覆盖失败现在为 `Failed/DigestCoverageGap`，且不暴露 `state_view`。

P2-1 已关闭。P2-2（CRC32 非密码学认证）仍为已知边界，不是新缺陷；需在 R3 前以可信 expected 钉扎或未来签名关闭。

---

## 10. 是否具备 R2-B3B 正式封板条件

**技术行为：满足封板标准；正式封板：CONDITIONAL。**

已满足：

1. P2-1 已修复：`RequireForEveryEvent` 对已应用尾部 Input-only 强制 `Failed/DigestCoverageGap`，不再被 `Partial` 掩盖；证据计数与缺口位置保留，失败不暴露状态。
2. P3 表述已修正：`decisions_complete` 空真值、`needs_external_reconciliation` 非恒真、Marker `config_digest` 派生、`DecisionGap`/`DecisionMissing`、`Digest.core_sequence` 定义。
3. 全量 Debug/Release/ASan 均 700/700，Replay 48/48，聚焦 245/245；无新 P0/P1；ASan 无报告。

仍为 CONDITIONAL 的条件：

1. **Git 证据绑定**：本轮按授权未 commit/push/reset/clean；审查过的 B3B 工件仍未跟踪。正式封板必须把 `source-hashes-after.txt` 的确切字节集 commit/tag，否则 SHA256 只绑定工作区。
2. **P2-2 书面接受**：CRC32 不提供密码学真实性；R3 必须使用可信 `expected_identity`/`expected_config`/`expected_run_id`（或未来签名），不得把未钉住的 `ReplayResult` 当作外部真实性证明。

在这两项关闭/书面接受后，R2-B3B 可正式封板。

---

## 11. 是否具备规划 R2-B4 的条件

**具备规划条件，但不具备自动进入实施/封板的条件。**

- Replay Engine 的严格 Digest 覆盖、Input-only 两模式、TailIncomplete、Decision/Digest 全字段、隔离、异常/资源安全均已由最终源码与三配置回归复核。
- R2-B4 规划必须以本报告的 P2-1 关闭、P2-2 书面接受与 R3 钉扎要求为前提。
- 继续保持：不产生 Ready/DispatchEligible/RecoveryCertificate，不覆盖生产 CoreLoop，不发送/撤单，不修改 Journal，不进入 R3/R4。
- 本轮按授权暂停；不实现 RecoveryCertificate、JournaledDispatchGate 或真实 CTP 发送；不 commit/push/reset/clean。

---

## 最高标准复核

强制 Digest 覆盖策略现在是真正的强制的：任何已应用事件（包括 opt-in 尾部 Input-only）缺少所要求的 Digest，都会被判定为 `Failed/DigestCoverageGap`，不会被 `Partial` 状态掩盖；失败结果保留真实计数与缺口位置，但不暴露可接管的 `state_view`，且不具备任何发送/派发资格。Input-only 默认策略保持不变，opt-in 也不会自动产生真实交易发送资格。

**最终结论：CONDITIONAL PASS。**
