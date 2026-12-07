# M1D-R2B3A · CoreState 确定性重放引擎契约设计（实施准备）

日期：2026-12-07。任务编号：`M1D-R2B3A-REPLAY-CONTRACT`。

本轮只做契约设计与 B3-B 实施准备：未修改生产源码、测试、CMake；未实现 Replay Engine、Snapshot、RecoveryCertificate、JournaledDispatchGate；未执行真实 CTP 发送；未 commit/push/reset/clean。本文只新增本文件。

---

## 0. 结论先行

**R2-B3A 设计结论：CONDITIONAL PASS。**

设计已完成，B3-B 可以启动，但必须同时满足第 11 节的实施前置条件。当前没有“必须修改已封板生产语义才能重放”的硬阻断项；但存在四项必须在 B3-B 前明确接受的条件：

1. **v1 重放布局**只接受当前 Producer 真实产生的单记录 Batch 布局（Marker、TxInput、TxDecision、StateDigest 各自独立 Batch）；多记录业务 Batch 不属于 v1。
2. `StateDigest.core_sequence` 的语义固定为“该 `through_event_seq` 对应的 `StepResult.core_sequence`”，**不是** CoreLoop 内部的累计 `sequence_`。
3. StateDigest 是可选证据；Marker 未持久化“是否要求每步 Digest”的策略，因此默认只能“存在则校验”，不能把缺失当作已验证，也不能把缺失自动当作失败。
4. Input-only 只允许在显式 opt-in 的 `InternalStateReconstruction` 模式下、作为**最后一个业务事件**重建内部状态；默认 `EvidenceStrict` 不应用 Input-only，任何模式都不得产生 Ready/发送资格。

本轮最重要的源码事实：

- RecoveryMarker 确实是 **batch 1 的第 1 条记录、record sequence=1**；文件 Header 在它之前，但 Header 不是 record。
- 当前 JournalCoordinator **每个 Batch 只放 1 条记录**：Marker=record 1、第一个 TxInput=record 2、其 TxDecision=record 3、可选 StateDigest=record 4；下一个 TxInput=record 5，以此类推。
- **event_seq 与 Journal Record Sequence 明确分离**：event_seq 在业务 payload 内，从 Marker 的 `initial_event_seq=1` 开始；Journal Sequence 是 record header 的全局连续序号。
- TxDecision 通过 `event_seq + input_batch + input_last_sequence` 关联 TxInput。由于当前 TxInput 是单记录 Batch，Decision 未保存的 `input_first` 可由该 Batch 推导；但 Decision **没有**保存 input first、input writer、reservation ID，也没有保存 event kind。B3 必须验证单记录 Batch 不变量，不能假设任意 Batch 都可精确关联。
- StateDigest 覆盖 `through_event_seq` 时的 canonical state，但 **不覆盖 `ingress_sequence_`**；ingress 由每条 TxDecision 分别校验。StateDigest 的 CRC32 不是密码学证书。
- `StepHarness::run()` 按 `(LogicalTime, insertion)` 排序，**不能**用于按 Journal event_seq 顺序重放，尤其不能用于重放记录中的 LogicalTime 回退（OutOfOrderTime）。B3-B 必须直接驱动 `CoreLoop::step`。
- 当前生产不存在发送路径：`SendState::NotImplemented`，`RequestFutureOperation::SendOrder` 仅返回 NotImplemented。R2-B3 仍必须把“零外部副作用”作为结构性约束，而不是依赖未来不出现发送路径。

---

## 1. Git 基线与只读审查

### 1.1 实际 Git 状态

本轮开始时：

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`104fb5e6c00234ef8901235a72896035804a2c77`
- `origin/main`：同一 commit
- 工作区已有修改（不是本轮产生）：
  - tracked M：`project03/CMakeLists.txt`、`project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`、`project03/tests/journal_worker_tests.cpp`
  - untracked：`project03/include/p03/journal_coordinator.hpp`、`project03/src/journal_coordinator.cpp`、`project03/tests/journal_coordinator_tests.cpp`、`project03/tests/test_header_compile.cpp`、R2-B2A 报告/证据、`.idea/`
- 本轮未对上述任何文件做修改；只新增本契约文档。

### 1.2 已核对的上游契约

- `M1D_RECOVERY_DISPATCH_DESIGN.md`（R0）
- `M1D_R1_READONLY_JOURNAL_SCAN_REPORT.md`（R1）
- `M1D_R2_CORESTATE_REPLAY_CONTRACT.md`（R2-A）
- `M1D_R2B0_BUSINESS_JOURNAL_CONTRACT.md`（R2-B0）
- `M1D_R2B1_BUSINESS_CODEC_REPORT.md`（R2-B1）
- `M1D_R2B2A_JOURNAL_COORDINATOR_REPORT.md`、`M1D_R2B2A_FINAL_ACCEPTANCE.md`、`M1D_R2B2A_P2_RESULT_FIX_REPORT.md`（R2-B2A）
- `M1D_PHASE_C_C3D_CONTRACT.md`、`M1D_PHASE_C_C3E_CONTRACT.md`（持久化/故障事实边界）

### 1.3 本轮核对的关键真实源码

| 事实 | 源码 |
|---|---|
| CoreLoop 单写者、同步 step | `src/core.cpp:193-237` |
| canonical_state 覆盖范围 | `src/core.cpp:481-525` |
| ID 序列初值 | `src/core.cpp:42-46` |
| DayBoundary 只提出 next_day、不改 config/anchor | `src/core.cpp:371-380` |
| Journal Batch/Record 序列校验 | `src/journal_format.cpp:85-115` |
| Coordinator 单记录 Batch、record seq=produced+1 | `src/journal_coordinator.cpp:166-193` |
| Marker 是 batch 1 首记录 | `src/journal_coordinator.cpp:264-292` |
| Input→durable→ACK→step→Decision→Digest | `src/journal_coordinator.cpp:399-566` |
| Decision 字段 | `src/business_journal_codec.cpp:555-608` |
| StateDigest 字段 | `src/business_journal_codec.cpp:609-638` |
| RecoveryMarker 字段 | `src/business_journal_codec.cpp:639-692` |
| Codec 严格解码/上限 | `src/business_journal_codec.cpp:131-144`、`480-504` |
| R1 verified prefix/TailIncomplete | `src/journal_scan.cpp:118-193` |
| R1 identity/epoch 连续性 | `src/journal_scan.cpp:161-181` |
| StepHarness 按时间排序 | `src/step_harness.cpp:11-20` |
| 无发送路径 | `include/p03/oms.hpp:8,26`；`src/core.cpp:59-63` |

---

## 2. 真实 Journal 记录流（最高优先级）

### 2.1 当前 Producer 的实际顺序

以当前 `JournalCoordinator` 为准，实际顺序是：

```text
JournalFileHeader（192B，不是 record）
Batch 1 / record seq 1 : RecoveryMarker
Batch 2 / record seq 2 : TxInput(event_seq=1)
Batch 3 / record seq 3 : TxDecision(event_seq=1, input_batch=2, input_last_sequence=2)
Batch 4 / record seq 4 : StateDigest(through_event_seq=1)   [可选]
Batch 5 / record seq 5 : TxInput(event_seq=2)
Batch 6 / record seq 6 : TxDecision(event_seq=2, input_batch=5, input_last_sequence=5)
...
```

若 StateDigest 未启用，则第 4 条 record 不存在，第二个 TxInput 直接是 record 4。**B3 不得假设 `journal_record_seq == 2*event_seq` 或 `event_seq+1`**；必须按 record type 与 payload 解析。

### 2.2 逐项回答

| 问题 | 实际结论 | 证据 |
|---|---|---|
| Marker 是否第一条业务记录？ | **是**。它是 batch 1 的第 1 条记录，record sequence=1；Header 在它之前但不是 record。 | `journal_coordinator.cpp:264-292`；`admit_record` 在 `produced_sequence_=0`、`next_batch_=1` 时写入 record 1（`:166-193`） |
| TxInput 与 TxDecision 是否使用不同 Journal Record Sequence？ | **是**。每条记录在全局 record sequence 上连续递增；Input 与 Decision 是不同 record。 | `journal_coordinator.cpp:175-177`；`journal_format.cpp:93-107` |
| event_seq 与 Journal Sequence 是否明确分离？ | **是**。event_seq 在 TxInput payload；Journal Sequence 在 record header。 | `business_journal_codec.cpp:529-536`；`journal_format.hpp:35-40` |
| 各记录能否精确关联到同一业务事务？ | **在 v1 单记录 Batch 布局下可以**。Decision 保存 `event_seq + input_batch + input_last_sequence`；Input 保存 `event_seq`；Input Batch 只有一个 record，因此 `first == last`。B3 必须验证该不变量。 | `business_journal_codec.cpp:555-577`；`journal_coordinator.cpp:468-472` |
| Decision 是否完整绑定 Input 的真实 Batch Boundary？ | **部分绑定**。保存了 `input_batch` 与 `input_last_sequence`，未保存 `input_first`、input writer/epoch、input record type。当前单记录 Batch 下可推导完整 boundary；多记录 Batch 下不可精确判定是哪一条 record。 | 同上；`JournalBatchBoundary` 定义见 `journal_facts.hpp:28-38` |
| Digest 是否有明确覆盖范围？ | **有事件边界，但不是全状态/全外部证明**。`through_event_seq` 指向已应用的业务事件；覆盖该事件后的 `canonical_state()` 的 size/CRC、config digest、trading_day、anchor_epoch、`StepResult.core_sequence`。不覆盖 `ingress_sequence_`、外部真实状态、后续记录或发送事实。 | `business_journal_codec.cpp:609-638`；`core.cpp:481-525` |
| 记录中断时哪些事实仍可信？ | 只有 R1 验证过的完整 Batch/Record 字节是文件事实。完整 Batch 的 CRC/尾标有效；完整 Decision 表示记录曾被编码，不表示旧进程 Durable/ACK；完整文件不等于已 fsync。 | `journal_scan.cpp:118-193`；R1 报告 §8；C3-E 契约 §1 |

### 2.3 必须明确的事实边界

1. **Header + 完整 Batch 只证明文件字节可解析**，不证明写入前已 `FlushFileBuffers`，也不证明 Owner ACK。ACK/durable 是进程内事实，崩溃即丢失。
2. **RecoveryMarker 是文件事实**，不是 RecoveryCertificate；它不能证明外部状态、不能授权发送。
3. **Decision 是记录结果**，不是“该 Step 在旧进程一定执行过”的证明。Input-only 可能是“已 step 但 Decision 丢失”，也可能是“Durable+ACK 但尚未 step”。
4. **StateDigest 是可选证据**。当前 Producer 的 `require_state_digest_per_step` 未写入 Marker；Replay 无法从文件判断它是关闭、还是开启后某步失败。因此缺失只能表达为“未验证”，不能表达为“已验证”或“必然失败”。
5. **canonical_state 不是 Snapshot**（`core.cpp:481-482`）；R2-B3A 不实现 Snapshot，v1 只能从 Marker + 全量业务记录重建。

---

## 3. 崩溃窗口恢复规则

### 3.1 总原则

R2 只允许：

- 对一个完整的 `TxInput` **执行一次纯 `CoreLoop::step`**；
- 对“旧进程可能已执行、但 Decision 未持久化”的事件，在严格隔离条件下做**确定性内部状态重建**；
- 绝不把旧发送意图再次发送到交易所。

禁止：

- 旧意图重发；
- 依据 `max Journal Sequence` 判断恢复成功；
- 跳过缺失/损坏/未知记录；
- 自动修正历史状态；
- 在重放期间写文件、外部查询、CTP 回调、自动撤单/补单；
- 把部分重放状态覆盖到生产 CoreLoop。

### 3.2 十个崩溃窗口

| # | 窗口 | 文件可观察事实 | 仍然可信 | B3 处置 | 结果标记 |
|---|---|---|---|---|---|
| 1 | 只有 RecoveryMarker | Header + batch 1 marker | Marker 配置/初始 CRC（若验证通过） | 构造初始 CoreLoop；无业务事件；不声明外部状态完整 | `MarkerOnly`；`uncertainty.external_truth_unverified=true` |
| 2 | Marker + Input，但尚无 Decision | Marker + 完整 TxInput；Decision 缺失 | Input 字节是完整文件事实；旧进程是否 step 未知 | 默认 EvidenceStrict：不应用 Input，状态停在最后一个 Decision-verified 事件；opt-in InternalStateReconstruction：应用一次 Input，标记 Decision 缺失 | `Partial`；`input_only_tail`；`decision_missing`；`step_outcome_recorded=false` |
| 3 | Input Durable+ACK 后、Step 前崩溃 | 同 2（文件无法区分） | Input 可能已 Durable/ACK，但无 Decision | 同 2。内部模式应用 Input 只产生内部状态；不得外发 | 同 2；`input_may_be_unstepped_or_stepped=true` |
| 4 | Step 后、Decision 写入前崩溃 | 同 2（文件无法区分） | Input 完整；Step 可能已发生 | 同 2。内部模式重新执行一次纯 step；无 Decision 可对比 | 同 2；`input_may_be_unstepped_or_stepped=true` |
| 5 | Decision 写入部分字节后崩溃 | R1 通常 `TailIncomplete`，verified prefix 到 Input；partial Decision 不属于前缀 | 只有完整前缀可信；partial 字节是尾部证据 | 不解析 partial Decision；默认停在最后一个 Decision-verified 事件/前缀；内部模式可把最后完整 Input 当作 input-only（仅当它是最后业务事件） | `Partial`；`tail_incomplete`；`tail_may_contain_decision` |
| 6 | Decision 完整可解析，但原进程 Durable/ACK 状态未知 | 完整 Decision 字节；无进程事实 | Decision 内容可读；Durable/ACK 不可重建 | 把它作为“文件记录的 Decision”对比；不标记为 durable/acknowledged | `uncertainty.durable_ack_not_reconstructible=true` |
| 7 | Input + Decision，没有 Digest | 完整 Input/Decision；无 Digest | Decision 可对比；无 canonical 摘要验证 | 正常重放并对比 Decision；不把缺失 Digest 当作已验证或失败 | `uncertainty.digest_absent=true`；`digest_coverage_complete=false` |
| 8 | Input + Decision + Digest 完整 | 完整三类记录 | 可用 Digest 验证 canonical state | 重放并对比 Decision；计算 canonical size/CRC 等并对比 Digest；全部匹配才算该事件验证通过 | `Complete`（若无其他不确定性） |
| 9 | Digest CRC 或 StateDigest 不匹配 | 完整 Digest 但与重放不一致 | Digest 是可检测分歧的证据；不证明哪一方“正确” | **立即停止**；保留首个不一致位置/字段/记录值/重放值；不继续后续事件；不修正状态 | `Failed`；`failure=DigestMismatch` |
| 10 | Input/Decision 关联错误、序号冲突或记录缺失 | 结构上可解析但业务关联不成立 | 只能相信失败点之前的 verified prefix | **立即停止**；不跳过；不把后续记录当成新事务；保留 prefix 证据 | `Failed`；`failure=DecisionAssociation`/`SequenceGap`/`DuplicateEvent`/`DecisionMissing` |

### 3.3 Input-only 的允许条件

Input-only 指：存在完整 TxInput，但没有对应 TxDecision。它可能来自窗口 2/3/4/5/6 的交错。

#### 默认：`EvidenceStrict`

- **不应用** Input-only；
- 返回最后一个 Decision-verified 事件的状态；
- 结果标记 `input_only_tail=true`、`decision_missing=true`；`last_applied_event_seq == last_verified_event_seq`（Input-only 未应用，二者都停在最后一个 Decision-verified 事件）；
- 不声称“全部事务已完成校验”；
- 不产生 Ready/发送资格。

#### opt-in：`InternalStateReconstruction`

仅当以下**全部**成立时，才应用一次 Input-only：

1. Marker 已验证；初始 CoreLoop 构造与 initial CRC 检查通过。
2. Input 位于 R1 verified prefix 内，所在 Batch 完整、CRC/尾标有效、单记录 TxInput。
3. Input 解码成功；`event_seq` 恰好是期望的下一个 event_seq（连续、无重复）。
4. 该 event_seq 在 verified prefix 中**没有** TxDecision；也没有任何后续 TxInput。
5. 该 Input 是 verified prefix 中**最后一个业务事件**；其后最多只有不可解析/不完整尾部字节。
6. 当前 Producer 不变量下最多一个 Input-only 尾部事件；若发现两个或更多，视为 `DecisionGap` → Failed。
7. 其后没有 StateDigest 声称覆盖该 event_seq；否则 `DigestWithoutDecision` → Failed。
8. 应用时只调用一次 `CoreLoop::step(input.event, input.logical_time)`；不写 Decision、不写文件、不外发。

应用后的结果必须标记：

- `input_only_applied=true`；
- `decision_verified=false`；
- `step_outcome_recorded=false`；
- `input_may_be_unstepped_or_stepped=true`（文件无法区分窗口 3 与 4）；
- `tail_may_contain_decision`（若 R1 TailIncomplete）；
- `requires_external_reconciliation=true`；
- `status=Partial`（`DigestPolicy::VerifyWhenPresent`），绝不是 `Complete`；
- 若 `DigestPolicy::RequireForEveryEvent`，已应用的 Input-only 缺少必需 Digest，必须 `Failed/DigestCoverageGap`，不得降级为 `Partial`；证据计数与缺口位置保留，但不暴露可接管状态。

#### 禁止的 Input-only 情况

- 非最后一个业务事件；
- 后面还有 TxInput；
- 多个 Input-only；
- Input 不完整/CRC 失败/identity 不匹配；
- event_seq 不连续或重复；
- 有 Decision 但无法关联；
- 有 Digest 覆盖该事件；
- 试图把 Input-only 状态用于 Ready/发送/证书。

### 3.4 TailIncomplete

R1 `TailIncomplete` 只表示最终记录/尾标结构截断；已验证前缀仍然可信。B3 必须：

- 只使用 `complete_bytes` 范围内的完整 Batch；
- 保留 `scanned_bytes`/`tail`/`first_failure`/partial offset 作为证据；
- 不静默抹除、不自动截断、不把尾部字节当作已验证；
- 若尾部可能包含 Decision，标记 `tail_may_contain_decision`；
- 若尾部导致业务覆盖无法确定，结果必须 `Partial` 或 `Failed`，不能 `Complete`。

---

## 4. 确定性重放契约

### 4.1 输入与顺序

重放输入是：

1. R1 的 verified prefix（`Clean` 或 `TailIncomplete`；`Empty` 因无 Marker 而拒绝）；
2. 同一前缀内由 `decode_journal_file_header`/`decode_journal_batch` 解码出的 Batch/Record；
3. Business Codec 解码出的 `BusinessInput` / `BusinessDecision` / `BusinessStateDigest` / `BusinessRecoveryMarker`。

顺序规则：

- 按 Journal Batch number 严格递增；
- Batch 内按 record sequence 严格递增；
- 业务事件按 `event_seq` 严格递增，从 `marker.initial_event_seq`（v1 必须为 1）开始，每次 +1；
- **不按 LogicalTime 排序**；
- 不按记录到达时间/墙钟排序；
- 不重新排列同一 LogicalTime 的事件；Journal 顺序就是唯一顺序。

### 4.2 逐事件算法

对每个 event_seq：

1. 解码 TxInput；校验 event_seq 连续、Batch 单记录、record type/schema 匹配。
2. 在输入之后、下一个 TxInput 之前定位其 TxDecision；校验 `decision.event_seq == input.event_seq`、`input_batch` 指向该 Input Batch、`input_last_sequence == input boundary.last`。
3. 用 Marker 的完整 CoreConfig 构造一个**隔离的 CoreLoop**（只构造一次）；初始 canonical CRC 必须等于 `marker.initial_canonical_crc32`。
4. 调用一次 `core.step(input.event, input.logical_time)`；捕获 `StepResult`。
5. 将 `StepResult` 的全部编码字段与 Decision 精确比较：
   - `error`
   - `applied`
   - `admission`
   - `command`（instance/serial）
   - `core_sequence`
   - `ingress_sequence`
   - `order`（optional 存在性与 instance/serial）
   - `cancel`（optional 存在性与 instance/serial）
6. 若存在 StateDigest，计算重放后的 `canonical_state()`，逐项比较：
   - `through_event_seq` 必须等于当前 event_seq；
   - `core_sequence` 必须等于本次 `StepResult.core_sequence`；
   - `canonical_size` 必须等于重放 canonical 字符串长度；
   - `canonical_crc32` 必须等于重放 canonical 的 CRC32；
   - `config_digest` 必须等于 Marker 配置重算值；
   - `trading_day` 必须等于 Marker `config.anchor.day`；
   - `anchor_epoch` 必须等于 Marker `config.anchor.epoch`。
7. 只有 Decision（以及存在时的 Digest）全部匹配，才把该 event_seq 记为 Decision-verified。
8. 任何不匹配立即停止；不得继续后续事件。

### 4.3 Digest 发射节拍

v1 只接受当前 Producer 的真实节拍：StateDigest 紧跟其 Through Event 的 TxDecision，位于下一 TxInput 之前；一个 Digest 只覆盖一个 `through_event_seq`。若未来改为周期/多事件边界 Digest，必须新增布局/契约；B3-B 不得自行把“周期 Digest”解释成逐事件 Digest。

### 4.4 为什么不能直接用 StepHarness

`StepHarness::run()` 会按 `(at, insertion)` 排序（`src/step_harness.cpp:11-20`）。Journal 重放要求：

- 按 event_seq/Journal 顺序；
- 保留记录的 LogicalTime，即使时间回退；
- 让 `CoreLoop::step` 返回 `OutOfOrderTime` 并记录其 `ingress_sequence` 推进。

因此 B3-B 必须直接驱动 `CoreLoop::step`。StepHarness 只适合在测试中生成“时间非递减”的独立期望轨迹，不能作为重放引擎。

### 4.5 Reject / Blocked / NotImplemented

所有 16 种 `BusinessEvent` 输入都必须记录并重放，包括：

- 非 critical Reject：只推进 `ingress_sequence`，不推进 command/core sequence；
- critical evidence Reject：推进 command/core sequence，可能 quarantine；
- `RequestFutureOperation`：返回 Blocked/NotImplemented，不产生业务效果；
- `DayBoundary`：返回 Blocked、`applied=true`，推进 command/core sequence；
- `KillRequested`：改变 mode，后续事件可能 Halted。

重放不得根据 Decision 的 `error`/`applied` 过滤事件；Decision 只用于比较，不用于驱动状态。

### 4.6 明确禁止

- 跳过未知/不支持 record/event；
- 跳过 Decision/Digest 不匹配；
- 用当前进程默认配置替代 Marker；
- 用 Marker 的 `run_id`/`recovery_epoch`/`loss_generation`/`latch_version` 授权或发送；
- 用最大 Journal Sequence 宣称恢复成功；
- 自动截断/修复/重排；
- 重放两次同一事件；
- 重放期间写文件、外部发送、CTP 回调、自动撤单。

---

## 5. Input-only 与尾部不完整

### 5.1 四种情况

| 情形 | 定义 | 文件格式合法性 | 业务覆盖完整性 | 内部重放确定性 | Decision/Digest 校验 | 未解决不确定性 |
|---|---|---|---|---|---|---|
| A | 完整 TxInput，缺 TxDecision | 完整 Batch/record 合法 | 该事件未被 Decision 证明 | 可确定地执行一次 step（若允许内部模式） | 无 Decision 可对比 | 旧进程是否 step、是否 Durable/ACK、尾部是否有 Decision 均未知 |
| B | TxDecision 记录不完整 | R1 `TailIncomplete` 或 `Corrupt` | 只有前缀完整 | 不解析 partial Decision | 无法校验 | partial 字节内容/长度未知 |
| C | R1 返回 TailIncomplete | 前缀合法，最终尾部结构截断 | 只到 verified prefix | 只对前缀确定 | 只对前缀内 Decision/Digest | 尾部可能含 Decision/Digest/下一 Input |
| D | Journal 尾部可解析但不含完整业务事务 | 可能是 Marker-only、无业务记录、只有未知/保留 record | 无完整业务事务或只有部分 | 只到最后一个完整事件 | 无 | 业务覆盖未完成 |

### 5.2 `r2_eligible` 不等于 Ready

R1 的 `r2_eligible=true` 仅对 `Clean/Empty/TailIncomplete` 成立（`journal_scan.hpp:50`）。它只是“可以进入 R2 评估”的前置条件，不是：

- durable/ACK 证明；
- 业务覆盖完整性证明；
- Decision/Digest 校验通过；
- RecoveryCertificate；
- Ready/Paused；
- DispatchGate 可开启；
- 发送资格。

B3 必须把 `r2_eligible` 当作输入前置，而不是结果。

### 5.3 结果状态

- `Complete`：所有业务 event_seq 都有匹配的 TxDecision；Digest 要么全程缺失，要么在所有已应用事件上全部匹配；无 TailIncomplete/Input-only/未知记录。`Complete` **只表示内部业务重放完整**，不是外部恢复完成。若 Digest 全程缺失，必须同时报告 `digest_absent=true` 且 `digest_verified=0`，不得声称 canonical 摘要已验证。
- `Partial`：Decision-verified 前缀存在，但存在 Input-only 尾部、TailIncomplete、部分事件有 Digest 而部分没有、或文件尾部未解释。必须列出未解决项。
- `MarkerOnly`：Marker 验证通过，无业务事件；内部初始状态可重建，但外部覆盖未评估。
- `EmptyJournal`：只有 Header，无 Marker；不可重放。
- `Failed`：任何完整性问题、关联错误、Decision/Digest 分歧、配置错误、资源错误或禁止布局；可在诊断字段中保留 prefix，但不得把 prefix 当完整结果。

---

## 6. ID、序号与去重

### 6.1 身份域

| 身份域 | 来源 | 重放检查 | 重复/冲突处理 |
|---|---|---|---|
| Journal Identity | Header journal id | R1 header/batch identity 一致；Marker Batch writer 与 Header 一致 | 任一不一致 → `IdentityMismatch` → Failed |
| WriterEpoch | Header created_writer_epoch | 每个 Batch writer epoch 与 Header 一致 | 新 epoch/混合 epoch → `EpochMismatch` → Failed；不得把新 epoch 当续写 |
| Journal Batch Number | Batch header | 第一个 Batch=1、previous_last=0；后续 batch=prev+1、prev_last=prev.last | gap/duplicate/conflict → Failed（R1 已分类） |
| Journal Record Sequence | Record header | 每个 Batch 内 first=previous_last+1、连续递增；全局跨 Batch 连续 | gap/duplicate/conflict → Failed |
| event_seq | TxInput payload | 从 marker.initial_event_seq（v1=1）严格 +1；每个 event_seq 恰好一条 TxInput | gap/duplicate/同序号异内容 → Failed；不做“同内容去重” |
| Decision event_seq | TxDecision payload | 必须匹配某条已读 TxInput；每个 event_seq 恰好一条 Decision | orphan/duplicate/提前/晚于下一 Input → Failed |
| Input Batch Association | Decision.input_batch + input_last_sequence | Input Batch 必须单记录 TxInput；boundary.last == decision.input_last_sequence；boundary.first == boundary.last | 多记录/不匹配 → `DecisionAssociation` → Failed |
| Order ID | Decision.order + CoreLoop 生成 | 重放生成的 `StepResult.order` 与 Decision 精确一致；canonical/digest 覆盖 | 不一致 → `DecisionMismatch` → Failed |
| Command ID | Decision.command + CoreLoop 生成 | 精确一致 | 不一致 → Failed |
| Cancel ID | Decision.cancel + CoreLoop 生成 | 精确一致 | 不一致 → Failed |
| Reservation ID | CoreLoop 生成；不在 Decision | **无逐事件 Decision 校验**；只能由 canonical/digest 覆盖（Order canonical 含 reservation serial） | 无 Digest 时标记 `reservation_id_unverified`；不得声称已验证 |
| Client ID | SubmitOrder payload | CoreLoop 用 `ClientRequestKey{strategy, client_id}` 去重；重放同样执行 | 相同 intent → Duplicate；不同 intent → EvidenceConflict；必须与 Decision 一致 |
| TradeKey | TradeReport payload | CoreLoop `ExecutionLedger::classify` 去重；重放同样执行 | Identical → Duplicate；Conflicting → EvidenceConflict + quarantine；不得在重放层预先丢弃 |
| Core Sequence | StepResult.core_sequence | 与 Decision / Digest 精确比较；它是 command sequence，不是累计 canonical `sequence_` | 不一致 → Failed |
| Ingress Sequence | StepResult.ingress_sequence | 与 Decision 精确比较；每次 step 尝试都推进（含 Reject/OutOfOrderTime） | 不一致 → Failed；不得用 event_seq 代替 |
| LogicalTime | TxInput payload | 按 event_seq 顺序喂给 `step`；不排序、不替换、不用墙钟 | 时间回退必须重现 `OutOfOrderTime` 及其 ingress 推进；不一致 → Failed |
| TradingDay | Marker config.contract.day / anchor.day | 构造时强制 contract.day==anchor.day；DayBoundary 只提出 next_day，不改 config/anchor | 任何自动进入新日/替换 anchor → Failed |

### 6.2 规则

1. **顺序校验**：Journal Batch/Record 连续；event_seq 连续；Decision 必须在其 Input 之后、下一 Input 之前；Digest 必须在其 Decision 之后、下一 Input 之前。
2. **重复拒绝**：同一 event_seq 的第二条 TxInput（即使内容相同）→ Failed；同一 event_seq 的第二条 Decision → Failed；同一 through_event_seq 的第二条 Digest → Failed。
3. **同序号不同内容**：Fail。不得用“后者覆盖前者”或“内容相同就接受”。
4. **交易回报去重**：只依赖 CoreLoop `ExecutionLedger` 的 `TradeKey` 语义；重放层不另建 TradeKey 去重表，不跳过重复输入，因为跳过会改变 ingress sequence。
5. **ID 分配与重放一致**：重放不采用 Decision 中的 ID 作为输入；先用 Marker 配置构造 CoreLoop，再按事件重放生成 ID，最后与 Decision 比较。ID 序列初值：order=(instance, config.next_order)、command=(instance,1)、cancel=(instance,1)、reservation=(instance,2)、anchor=(instance,1)（`core.cpp:42-46`）。
6. **拒绝事件仍影响内部计数**：所有 TxInput 都 step 一次；Reject/Blocked/NotImplemented 也推进 ingress，critical 错误还可能推进 command/core sequence 并 quarantine。
7. **TradingDayBoundary**：`DayBoundary` 只设置 `proposed_day` 与 mode（`core.cpp:371-380`）；不改变 `config.contract.day`/`anchor`。后续事件仍受原 anchor day 约束；重放不得自动跨日。
8. **不得用一个裸 Sequence 代替所有身份域**：Journal Sequence、event_seq、core_sequence、ingress_sequence、Order/Command/Cancel/Reservation ID、TradeKey、LogicalTime 各自独立校验。

---

## 7. ReplayResult 与发送隔离

### 7.1 目标

`ReplayResult` 是 R3 的输入证据，不是 RecoveryCertificate、不是外部覆盖证明、不是发送许可。

它必须表达：

- 重放状态；
- Journal Identity / WriterEpoch；
- Marker / Config 验证结果；
- 已验证业务 event_seq 前缀；
- 已实际应用的内部事件数；
- 已核验 Decision 数量；
- 缺失 Decision 的事件范围；
- StateDigest 校验结果；
- 首个不一致位置和错误类型；
- TailIncomplete/Gap/Conflict 限制；
- 需要外部对账的状态；
- 内部 CoreState 的受控只读访问方式。

它**不得**包含或暗示：

- RecoveryCertificate 已生成；
- 外部覆盖完成；
- DispatchGate 可以开启；
- 真实订单可以发送；
- Ready/Paused/Consistent 等外部恢复结论。

### 7.2 建议的最小 API

```cpp
enum class ReplayMode : std::uint8_t {
    EvidenceStrict,               // 默认：不应用 Input-only
    InternalStateReconstruction   // opt-in：仅允许最后一个 Input-only 事件
};

enum class DigestPolicy : std::uint8_t {
    VerifyWhenPresent,            // 默认：存在则校验，缺失不单独判失败
    RequireForEveryEvent          // 调用方显式要求；缺失即失败
};

enum class ReplayStatus : std::uint8_t {
    EmptyJournal,   // 只有 Header，无 Marker；不可重放
    MarkerOnly,     // Marker 验证通过，无业务事件
    Complete,       // 所有业务事件 Decision 已验证；Digest 要么全程缺失，要么覆盖范围内全匹配；无未解决尾部
    Partial,        // 已验证前缀 + Input-only/TailIncomplete/部分事件有 Digest 而部分没有
    Failed          // 完整性/关联/Decision/Digest/配置/资源失败
};

enum class ReplayFailure : std::uint8_t {
    None,
    JournalScan,          // R1 非 Clean/TailIncomplete
    MissingMarker,
    MarkerLayout,         // 不是 batch1 record1 / 不是单记录 batch
    MarkerConfig,         // config CRC/digest/initial CRC/initial event_seq 失败
    UnsupportedLayout,    // 多记录业务 batch、记录顺序/类型不支持
    UnsupportedSchema,    // 外层/内层 schema 不支持
    UnknownRecordType,
    UnknownEventKind,
    SequenceGap,
    DuplicateEvent,
    DuplicateRecord,
    DecisionMissing,
    DecisionGap,
    DecisionAssociation,
    DecisionMismatch,
    DigestMismatch,
    DigestWithoutDecision,
    DigestCoverageGap,
    ConfigMismatch,
    IdentityMismatch,
    EpochMismatch,
    ResourceFailure,      // bad_alloc/length_error/file too large
    StepException,
    InternalFailure
};

struct ReplayOptions {
    JournalScanLimits scan_limits{};
    ReplayMode mode{ReplayMode::EvidenceStrict};
    DigestPolicy digest_policy{DigestPolicy::VerifyWhenPresent};
    std::optional<JournalIdentity> expected_identity{}; // 可选；缺省用 Header
    std::optional<CoreConfig> expected_config{};        // 可选；缺省用 Marker
    std::size_t max_diagnostics{16};                    // 有界
};

struct ReplayDiagnostic {
    ReplayFailure failure{ReplayFailure::None};
    std::uint64_t event_seq{};
    std::uint64_t journal_batch{};
    std::uint64_t journal_record_seq{};
    std::string field;        // 有界/截断
    std::string recorded;     // 有界/截断
    std::string replayed;     // 有界/截断
    std::string detail;       // 有界/截断
};

struct ReplayMarkerInfo {
    bool present{};
    std::uint64_t batch{};
    std::uint64_t record_seq{};
    std::uint64_t run_id{};
    std::uint64_t initial_event_seq{};
    std::uint32_t initial_canonical_crc32{};
    std::uint32_t config_digest{};
    std::uint64_t recovery_epoch{};
    std::uint64_t loss_generation{};
    std::uint64_t latch_version{};
    bool config_crc_ok{};
    bool config_digest_ok{};
    bool initial_crc_ok{};
    bool config_constructs_core{};
};

struct ReplayCoverage {
    std::uint64_t first_event_seq{};
    std::uint64_t last_verified_event_seq{};
    std::uint64_t last_applied_event_seq{};
    std::uint64_t input_records{};
    std::uint64_t decision_records{};
    std::uint64_t digest_records{};
    std::uint64_t applied_steps{};
    std::uint64_t decision_verified{};
    std::uint64_t digest_verified{};
    bool decisions_complete{};
    bool digest_coverage_complete{};
    std::optional<std::pair<std::uint64_t, std::uint64_t>> unverified_event_range{};
};

struct ReplayTailInfo {
    JournalScanStatus scan_status{JournalScanStatus::InvalidHeader};
    JournalScanTail scan_tail{JournalScanTail::Unknown};
    std::size_t complete_bytes{};
    std::size_t scanned_bytes{};
    std::uint64_t verified_sequence{};
    std::optional<JournalScanFailure> first_failure{};
    bool tail_may_contain_decision{};
};

struct ReplayUncertainty {
    bool input_only_tail{};
    bool input_only_applied{};
    bool decision_missing{};
    bool step_outcome_recorded{};
    bool input_may_be_unstepped_or_stepped{};
    bool tail_incomplete{};
    bool digest_absent{};
    bool digest_coverage_gap{};
    bool reservation_id_unverified{};
    bool durable_ack_not_reconstructible{};
    bool external_truth_unverified{};
    bool marker_external_latch_state_present{};
    bool needs_external_reconciliation{};
};

class ReplayStateView {
public:
    const CoreState& state() const noexcept;
    const CoreConfig& config() const noexcept;
    const BusinessScope& scope() const noexcept;
    std::string_view canonical_state() const noexcept;
    std::uint64_t last_event_seq() const noexcept;
    std::uint64_t last_core_sequence() const noexcept;
    std::uint64_t last_ingress_sequence() const noexcept;
    LogicalTime last_logical_time() const noexcept;
};

class ReplayResult { // move-only
public:
    ReplayStatus status{ReplayStatus::Failed};
    ReplayFailure failure{ReplayFailure::None};
    JournalIdentity journal_identity{};
    WriterEpoch writer_epoch{};
    ReplayMarkerInfo marker{};
    ReplayCoverage coverage{};
    ReplayTailInfo tail{};
    ReplayUncertainty uncertainty{};
    std::array<ReplayDiagnostic, 16> diagnostics{}; // 有效项由 diagnostic_count 指定
    std::size_t diagnostic_count{};
    std::size_t diagnostic_total{};
    std::uint64_t final_canonical_size{};
    std::uint32_t final_canonical_crc32{};
    bool external_effects{false};          // 恒为 false
    bool certificate_generated{false};     // 恒为 false
    bool dispatch_gate_touched{false};     // 恒为 false
    bool diagnostic_only{false};           // Failed 时为 true；仅诊断，不可作 R3 输入
    std::unique_ptr<ReplayStateView> state_view{}; // 只读；失败可为空
};

ReplayResult replay_journal_bytes(std::span<const std::byte>, const ReplayOptions& = {});
ReplayResult replay_journal_file(const std::filesystem::path&, const ReplayOptions& = {});
```

以上为设计草案；B3-B 可按既有代码风格精简。关键约束：

- `ReplayResult` 不包含任何 Ready/Dispatch/Certificate 字段；
- `state_view` 只读，不暴露 `CoreLoop::step`、可变 `CoreState` 或生产 Coordinator；
- `diagnostics` 固定上限，`diagnostic_total` 只计数；不得无界增长；
- `unverified_event_range` 最多一个；当前 Producer 不变量下最多一个 Input-only 尾部；若更多则 Failed；
- `external_effects`/`certificate_generated`/`dispatch_gate_touched` 恒为 false；不存在任何发送许可字段，用明确字段防止误用。
- `Failed` 时 `diagnostic_only=true`；即使保留 prefix 的 `state_view`，也不得作为 R3 输入或任何恢复结论。

### 7.3 受控 CoreState 访问

B3-B 在隔离的 `ReplaySession` 内构造 `CoreLoop`，成功后只暴露 `ReplayStateView`：

- `const CoreState& state()`：只读业务状态；
- `const CoreConfig& config()`：Marker 历史配置；
- `const BusinessScope& scope()`：Marker 历史 anchor scope；
- `canonical_state()`：重放后的规范摘要；
- last event/core/ingress/time：重放器跟踪的事实。

不提供：

- 可变 `CoreState&`；
- `CoreLoop` 句柄；
- 将状态 move/attach 到生产 `CoreLoop` 的 API；
- 任何发送/派发接口。

---

## 8. 异常与资源安全

### 8.1 失败分类

| 情况 | 处置 | 结果 |
|---|---|---|
| 解码失败（schema/record/event/长度/枚举/trailing） | 立即停止；不部分重放 | `UnsupportedSchema`/`UnknownRecordType`/`UnknownEventKind`/`Failed` |
| 分配失败（`bad_alloc`/`length_error`） | 捕获；释放临时资源；不暴露部分状态 | `ResourceFailure` |
| Core Step 异常 | 捕获；不重试 step；不写 Decision；停止 | `StepException` |
| canonical_state 异常/分配失败 | 捕获；停止；保留已验证前缀证据 | `ResourceFailure`/`StepException` |
| Config/Marker 不匹配 | 在 step 前停止；不替换当前配置 | `MarkerConfig`/`ConfigMismatch` |
| Identity/WriterEpoch 不匹配 | 停止；不跨 epoch 继续 | `IdentityMismatch`/`EpochMismatch` |
| ID 冲突/ID 不一致 | 停止；保留首个不一致字段 | `DecisionMismatch`/`InternalFailure` |
| StateDigest 分歧 | 停止；保留首个不一致事件/字段/CRC | `DigestMismatch` |
| Journal 文件超限 | 在分配前拒绝；不读 max 之后字节 | `ResourceFailure`（FileTooLarge） |
| Replay 中断/异常逃逸 | fail-closed；不返回可误用的完整状态 | `Failed` |
| 部分成功后遇到损坏记录 | 停止；保留已验证 prefix 作为诊断证据；不继续 | `Failed` |

### 8.2 资源与隔离

- 文件读取一次，R1 与解码使用同一稳定性边界；不得在 scan 与 decode 之间让文件变化（避免 TOCTOU）。
- `max_file_bytes`、`max_record_payload`、`max_batch_bytes`、`max_records_per_batch` 全部沿用既有格式上限；超限直接失败。
- CoreState 由 `CoreConfig::capacity` 约束；Replay 不新增无界缓存；诊断固定上限。
- 重放优先在隔离恢复上下文中构造 CoreLoop；不得接受正在运行的生产 CoreLoop 作为输出目标。
- 不允许重放期间执行文件写入、外部发送、CTP 回调、自动撤单/补单。
- 不允许把部分重放状态直接覆盖生产 CoreState；B3-B 不提供 attach/merge API。
- `Failed` 的 prefix 状态只能标记 `diagnostic_only` 并用于定位差异；不得作为 R3 输入或恢复结论。
- 不允许用当前进程默认配置替代 Marker；也不允许用当前交易日/当前 anchor 替代 Marker。

---

## 9. B3-B 最小实施方案

### 9.1 允许新增

- `include/p03/core_replay.hpp`
- `src/core_replay.cpp`
- `tests/core_replay_tests.cpp`
- 必要时新增 test-only journal builder/truncation/fault fixture（不进入生产路径）
- `CMakeLists.txt` 仅注册新 replay 模块/测试目标

### 9.2 禁止修改

- C1/C2/C3 持久化契约与 Journal 线格式；
- JournalWorker / JournalWriter / JournalAdmissionQueue / JournalFile；
- JournalCoordinator 的 Write-Ahead 顺序；
- CoreLoop / OMS / Risk / Funds 业务语义；
- V1.1 / ADR001–010 / PROJECT 01；
- 已封板测试断言。

### 9.3 组合方式

B3-B 的新 replay 模块只组合：

1. **只读文件读取 + R1 扫描**：一次性读取有界字节，使用同一 buffer 调 `journal_scan_bytes`（或等价的只读稳定读取）；不使用 Writer/Worker。
2. **C1 解码**：`decode_journal_file_header`、`decode_journal_batch`。
3. **R2-B1 Codec**：`decode_business_recovery_marker`、`decode_business_input`、`decode_business_decision`、`decode_business_state_digest`、`decode_business_config`。
4. **CoreLoop**：用 Marker 配置构造隔离实例，按 `event_seq` 顺序调用 `step`。
5. **canonical/CRC**：`CoreLoop::canonical_state()` + `journal_crc32`。

不引入：

- 新线程；
- 无界缓存；
- 新 Journal 线格式；
- 新发送路径；
- Coordinator/Worker 重构。

### 9.4 分批实施

#### B3-B1：只读装载 + Marker 验证 + 初始状态

- 新增 `ReplayOptions`、`ReplayResult` 骨架；
- 一次读取 + R1 扫描；
- 解码 Header/Batch 1/Marker；
- 校验 Marker 是 batch 1 record 1、单记录 Batch、config CRC/config digest、initial_event_seq=1；
- 用 Marker 配置构造 CoreLoop，校验 initial_canonical_crc32；
- 覆盖：EmptyJournal、MarkerOnly、Marker 缺失/位置错误/CRC 错误/配置无效。
- 退出标准：不执行任何业务 step；空/Marker-only 用例全绿；无文件写入/发送。

#### B3-B2：TxInput 顺序重放 + Decision 差分

- 按 event_seq 严格连续重放 Input；
- 校验单记录 Input Batch；
- 用 `event_seq + input_batch + input_last_sequence` 关联 Decision；
- 逐字段比较 StepResult；
- 覆盖：单事件、多事件、16 种事件、Reject/Blocked/NotImplemented、ID 确定性、TradeKey 去重、TradingDayBoundary、OutOfOrderTime。
- 退出标准：Decision 全部匹配的连续事务可重放；任何 mismatch 立即 Failed；无发送。

#### B3-B3：Digest + Input-only/Tail + 冲突分类

- Digest 存在则校验 size/CRC/config/day/anchor/core_sequence；
- Digest 缺失/混合覆盖分类；
- Input-only 的 EvidenceStrict / InternalStateReconstruction 两种模式；
- R1 TailIncomplete 保留；
- event_seq gap/duplicate、Decision 缺失/冲突、未知 record/event、关联错误；
- 结果状态 `Partial`/`Failed` 与 uncertainty 字段。
- 退出标准：所有冲突/尾部用例不静默、不跳过；Input-only 永远不产生 Complete/Ready。

#### B3-B4：资源/异常/无副作用 + 阶段验收

- allocation/file-too-large/read-failure 注入；
- Replay 期间零外部发送、零文件写入；
- 重放两次结果一致；
- 状态只读隔离；
- Debug/Release/ASan 全量 + `/W4 /WX`；
- 专项报告与阶段验收。
- 退出标准：P0/P1 为零；不自动进入 R3。

### 9.5 最小 API 边界

- `replay_journal_bytes` 是核心纯函数式入口（只读 span）；
- `replay_journal_file` 负责一次性稳定读取，随后复用同一 buffer；
- 不提供 `replay_into(CoreLoop&)`、`restore_into(Coordinator&)`、`apply_to_production()`；
- 不提供任何 dispatch/certificate/snapshot API。

---

## 10. 设计测试矩阵

图例：`E` = 可直接使用现有真实组件；`N` = 需要最小新测试设施（journal builder / truncation / fault fixture / test allocator）；`S` = 以源码/链接审计证明。

| # | 用例 | 期望 | 设施 |
|---|---|---|---|
| 1 | 空 Journal（只有 Header） | `EmptyJournal`，MissingMarker，不构造 CoreLoop | E：`encode_journal_file_header` |
| 2 | Marker-only | `MarkerOnly`，初始 canonical CRC 匹配，无业务事件 | E：Coordinator initialize/shutdown 或 Codec+Batch |
| 3 | 单事件完整事务 | `Complete`；Input/Decision 匹配；IDs 一致 | E：Coordinator + Replay |
| 4 | 多事件连续重放 | `Complete`；event_seq 连续；最终 canonical 一致 | E：Coordinator + Replay |
| 5 | 全部 16 种 BusinessEvent | 每种都能记录/重放；StepResult/ID 匹配 | E：Codec 16 事件已有；`N`：Replay fixture 生成对应 Input/Decision |
| 6 | Reject / Blocked / NotImplemented | ingress 仍推进；Decision 匹配；不因 error 过滤 | E：CoreLoop/Coordinator；`N`：事件场景 fixture |
| 7 | ID 确定性 | Order/Command/Cancel 与 Decision 一致；reservation 由 canonical/digest 覆盖 | E：CoreLoop/StepHarness；`N`：journal fixture |
| 8 | TradeKey 去重 | Identical→Duplicate；Conflicting→EvidenceConflict/quarantine；Decision 匹配 | E：ExecutionLedger/CoreLoop；`N`：重复 TradeReport journal |
| 9 | TradingDayBoundary | DayBoundary 只提出 next_day；不自动跨日；后续新单仍受原 anchor day 约束 | E：CoreLoop 测试已有；`N`：journal 场景 |
| 10 | Input-only | 默认不应用；opt-in 只应用最后一个；`Partial` + `decision_missing` | E：Coordinator fault injection / 文件截断；`N`：受控构造 |
| 11 | Decision 缺失（中间） | Failed `DecisionMissing`；不跳过 | `N`：journal builder |
| 12 | Decision 冲突 | Failed `DecisionMismatch`/`DecisionAssociation`；首个不一致字段 | `N`：篡改 Decision payload |
| 13 | Digest 缺失 | 默认不失败；`digest_absent`/未验证；不声称已验证 | E：Coordinator digest 默认关闭 |
| 14 | Digest 分歧 | Failed `DigestMismatch`；停止并保留证据 | `N`：篡改 Digest CRC/字段 |
| 15 | Marker Config 不匹配 | Failed `MarkerConfig`/`ConfigMismatch`；不 step | `N`：篡改 Marker config/CRC |
| 16 | event_seq gap | Failed `SequenceGap`；不跳过 | `N`：journal builder |
| 17 | event_seq duplicate | Failed `DuplicateEvent`；即使内容相同也不接受 | `N`：journal builder |
| 18 | Journal record sequence gap | R1 `SequenceGap`/Failed；不带病重放 | E：R1 测试已有；`N`：batch builder |
| 19 | R1 TailIncomplete | `Partial`/Failed；保留 `complete_bytes`/tail；不抹除 | E：R1 测试/截断合法 journal；`N`：truncation helper |
| 20 | CRC/格式损坏 | R1 `Corrupt`/Failed；不越过损坏继续 | E：R1 测试；`N`：byte mutation helper |
| 21 | allocation failure | Failed `ResourceFailure`；不泄漏部分状态 | `N`：test-only allocation/fault seam 或可控超限 |
| 22 | 重放期间零外部发送 | 无发送 API/网络/CTP 调用；文件只读 | `S`：源码/链接审计；E：只链接 Core+Replay |
| 23 | 重放后 DispatchGate 仍关闭 | 无 gate 对象/字段；结果无 Ready/发送许可 | `S`：源码审计；E：不存在 DispatchGate |
| 24 | 重放两次 | 同 bytes/options 两次 canonical/计数一致；无全局残留 | E：Replay |
| 25 | 关联错误（input_batch/last 错） | Failed `DecisionAssociation` | `N`：篡改 Decision 关联字段 |
| 26 | Digest 覆盖不连续/混合 | 分类为 `digest_coverage_gap`；后接事件时 Failed；仅尾部缺失可 Partial | `N`：journal builder |
| 27 | Config/Anchor 与 Marker 不一致 | Failed `ConfigMismatch`/`MarkerConfig`；不使用当前默认值 | `N`：expected_config / 篡改 marker |
| 28 | Marker 非首记录/额外记录 | Failed `MarkerLayout`；多记录业务 Batch 同样拒绝 | `N`：journal builder |
| 29 | 未知 record/schema/event kind | Failed `Unsupported*`/`Unknown*`；不跳过 | E：Codec 拒绝测试；`N`：外层 record 构造 |
| 30 | LogicalTime 回退 | 重现 `OutOfOrderTime`；ingress 推进；Decision 匹配 | E：Coordinator 允许提交回退时间；`N`：journal 场景 |
| 31 | reservation ID 验证边界 | 无 Digest 时标记 `reservation_id_unverified`；有 Digest 时由 canonical 覆盖 | E：CoreLoop canonical；`N`：断言 fixture |
| 32 | Decision 完整但 Durable/ACK 未知 | `uncertainty.durable_ack_not_reconstructible=true`；不伪造 durable/ACK | E：文件事实；`N`：无法从文件注入 ACK 事实（限制） |
| 33 | 多个 Input-only 尾部 | Failed `DecisionMissing`（实现分类；`DecisionGap` 保留未触发；当前 Producer 不可能） | `N`：journal builder |
| 34 | FileTooLarge / ReadFailed / UnstableInput | Failed `ResourceFailure`/`JournalScan`；不读超限 | E：R1 测试；`N`：Replay wrapper 断言 |
| 35 | Marker latch/loss 非零 | 记录为外部事实；不得静默注入/忽略；默认不宣称 Complete | `N`：篡改 Marker 字段 |

### 10.1 可直接使用现有真实组件

- `CoreLoop`、`CoreConfig`、`StepHarness`（仅测试期望轨迹）、`Business Codec`、`JournalBatch` 编解码、R1 Scanner、`JournalCoordinator`、`JournalWorker`、`JournalFile`、现有 `fixture.hpp` 事件构造。
- Codec 已覆盖 16 种事件 round-trip；Core/OMS/Risk/Funds 已覆盖主要业务语义；R1 已覆盖 CRC/尾/sequence/identity。
- Coordinator 已能产生真实 Marker/Input/Decision/可选 Digest，以及 Decision 写失败、Digest 失败等故障路径。

### 10.2 尚需最小测试设施

- **Journal builder**：把 Marker/Input/Decision/Digest 组装成单记录 Batch，支持自定义 event_seq、input_batch、record sequence、缺记录、重复记录、顺序错误。
- **Truncation/mutation helper**：在合法 journal 上截断最后 record/trailer、篡改 CRC/字段，用于 TailIncomplete/Corrupt/Digest mismatch。
- **Replay fixture**：为 16 种事件生成可重复的 pre-state + Input + 期望 Decision；部分可用 Coordinator 直接生成。
- **Allocation/fault seam**：B3-B 内部 test-only 注入 `bad_alloc`/`length_error` 或等价受控失败；不得把 seam 放入生产 Replay 路径。
- **No-side-effect guard**：源码/链接审计 + 只读文件前后字节/时间戳断言；当前无发送 API，不需要模拟交易所。
- **Digest policy**：由于 Marker 不持久化 digest 策略，测试需显式设置 `DigestPolicy`，不能从文件推断。

---

## 11. 风险门禁

### 11.1 P0（任一出现即停止）

1. 输入日志不完整，却宣称状态完全恢复。
2. 重放旧交易意图并导致外部重复发送。
3. ID/交易日/配置错配仍被接受。
4. Decision/Digest 分歧被忽略或自动修正。
5. 重放两次导致业务重复生效（重复 ID/重复订单/重复成交）。
6. 不确定状态被宣称 Ready/Consistent/DispatchEligible。
7. 部分恢复状态泄漏到生产 CoreLoop/Coordinator。
8. 修改已封板 C1/C2/C3 持久化语义或 Journal 线格式。

### 11.2 P1（必须在 B3-B 前/中关闭）

1. Marker 缺失/非首记录/额外记录被接受。
2. Input-only 被静默应用，或非尾部/多个 Input-only 被接受。
3. Decision 只按 event_seq 关联，未校验 input_batch/input_last_sequence/单记录 Batch。
4. Digest 缺失被当作已验证。
5. 用最大 Journal Sequence 或 `r2_eligible` 判断恢复成功。
6. 未知 record/event/schema 被跳过。
7. Reject/Blocked/NotImplemented 输入被过滤，导致 ingress/quarantine 不一致。
8. `StateDigest.core_sequence` 被误当成累计 `sequence_` 或事件计数。
9. Reservation ID 被声称为 Decision-verified（实际无逐事件字段）。
10. `TailIncomplete` 被静默抹除/自动截断。
11. LogicalTime 被排序、替换或用墙钟，导致 OutOfOrderTime 语义丢失。
12. DayBoundary 被当作自动跨日/自动换 anchor。
13. 重放层自行按 TradeKey/client_id 去重并跳过输入，改变 ingress。
14. scan 与 decode 之间存在 TOCTOU，读到不同文件内容。
15. 重放读取活动写入中的 Journal 或与 Writer 并发。
16. 修改 CoreLoop/Coordinator/Worker 以“方便重放”。

### 11.3 实施前置条件

B3-B 启动前必须书面接受：

1. **v1 单记录 Batch 布局**：Marker/Input/Decision/Digest 各自独立 Batch；多记录业务 Batch 为 `UnsupportedLayout`。
2. **`core_sequence` 语义**：等于 `StepResult.core_sequence`；若 Producer 所有者不同意，需先改契约/版本，B3-B 阻断。
3. **Digest 缺失策略**：默认 `VerifyWhenPresent`；若要求每事件必须有 Digest，必须先把该策略持久化到 Marker 或新增字段/版本，否则 B3-B 阻断。
4. **Input-only 政策**：默认 `EvidenceStrict`；若产品要求内部状态重建，启用 `InternalStateReconstruction` 但永不产生 Complete/Ready。
5. **无生产覆盖**：B3-B 只返回只读 ReplayStateView；不提供 attach/merge/restore-into-production。
6. **无发送/证书**：不实现 DispatchGate/RecoveryCertificate/Snapshot；R3 之前不得把 ReplayResult 转化为发送资格。
7. **不修改封板语义**：只新增 replay 模块与测试；Coordinator/Worker/Writer/Admission/CoreLoop 语义不变。

### 11.4 已发现的契约缺口（不擅自修改生产代码）

| 缺口 | 影响 | 处理 |
|---|---|---|
| Decision 未保存 input_first/input writer/input record type | 多记录 Batch 下无法精确关联 | v1 只接受单记录 Input Batch；多记录为 UnsupportedLayout |
| Decision 未保存 reservation ID | 无逐事件校验 | 仅 canonical/digest 覆盖；无 Digest 标记 `reservation_id_unverified` |
| StateDigest 未保存 `ingress_sequence` | Digest 不覆盖 ingress | 由每条 Decision 的 ingress 校验；Digest 只作补充 |
| Marker 未保存 digest 策略 | 无法区分关闭/失败 | 默认 VerifyWhenPresent；要求全覆盖需新契约/字段 |
| Marker 的 recovery/loss/latch 初始值与 CoreState 无直接映射 | 非零时不能确定是否应注入 runtime_fault | 记录为外部事实；默认不宣称 Complete；需 R3/新契约处理 |
| `canonical_state` 是实现定义的字符串摘要 | 跨编译器/平台不保证一致 | B3 在同一构建/实现内重放；CRC 只作分歧检测 |
| R1 只返回 boundary，不返回 decoded batches | B3 需再次解码 | B3 在单一 buffer 上 scan+decode；不修改 R1 语义 |
| StepHarness 按时间排序 | 不能用于 Journal 顺序重放 | B3 直接驱动 CoreLoop；StepHarness 仅测试辅助 |

---

## 12. 逐项回答

1. **哪些 Journal 记录组合允许内部重放？**
   - Marker + 连续的 `(TxInput + TxDecision)`，可选每事件 StateDigest；
   - Marker-only 允许重建初始内部状态，但不表示外部恢复完成；
   - 尾部最多一个 Input-only 仅在 opt-in 内部模式允许；
   - 中间缺 Decision、缺 Input、orphan Decision、Digest 无 Decision、未知 record/event、非单记录 Batch 均不允许。

2. **Input-only 如何处理？**
   - 默认 `EvidenceStrict` 不应用；
   - `InternalStateReconstruction` 仅在它是最后一个业务事件、event_seq 连续、无 Decision、无 Digest 覆盖、无后续 Input 时应用一次；
   - 结果 `Partial`，标记 `decision_missing`/`step_outcome_recorded=false`/`input_may_be_unstepped_or_stepped`；
   - 永不 `Complete`、永不 Ready、永不发送。

3. **Decision/Digest 如何校验？**
   - Decision：逐字段比较 `error/applied/admission/command/core_sequence/ingress_sequence/order/cancel`，并校验 `event_seq + input_batch + input_last_sequence` 与单记录 Input Batch 一致；
   - Digest：比较 `through_event_seq/core_sequence/canonical_size/canonical_crc32/config_digest/trading_day/anchor_epoch`；
   - 任一不匹配立即 Failed；不修正、不跳过。

4. **如何保证同一事件最多重放一次？**
   - event_seq 从 1 严格 +1；每个 event_seq 恰好一条 TxInput；
   - 每条 Input 之后最多一条 Decision，且必须在其后、下一 Input 之前；
   - 每条 Digest 最多一次，`through_event_seq` 严格递增；
   - 重放会话无持久化状态；同一 bytes 重放是纯函数，不会写回/追加；
   - 重复/乱序/冲突立即 Failed。

5. **如何保持历史 Config/Anchor 一致？**
   - 只使用 Marker 解码出的完整 CoreConfig（含 contract/calendar/anchor/risk/capacity/strategy/trade_mode）；
   - 校验 Marker config CRC、config_digest、initial_event_seq=1、initial_canonical_crc32；
   - 用该配置构造隔离 CoreLoop；不使用当前进程默认配置；
   - 可选 expected_config 只用于比较，不可替代 Marker；
   - DayBoundary 不改变 config/anchor；不自动跨日。

6. **ReplayResult 如何表达不确定性？**
   - `ReplayStatus` 区分 EmptyJournal/MarkerOnly/Complete/Partial/Failed；
   - `ReplayCoverage` 给出已验证/已应用/缺失范围；
   - `ReplayUncertainty` 明确 Input-only、Decision 缺失、TailIncomplete、Digest 缺失/不连续、reservation 未验证、Durable/ACK 不可重建、外部事实未验证；
   - 固定上限 diagnostics 保存首个不一致位置/字段/记录值/重放值；
   - `Failed` 时 `diagnostic_only=true`，prefix 状态不得作为 R3 输入；
   - 不含 Ready/Dispatch/Certificate/发送字段。

7. **如何确保零外部副作用？**
   - 重放只组合 R1 只读扫描、C1 解码、R2-B1 Codec、CoreLoop；
   - 不链接/不调用 JournalWorker/Writer/File 写入路径、LocalAdapterSession、DispatchGate、CTP、网络；
   - 隔离 CoreLoop，只读 ReplayStateView；
   - 文件只读、单次稳定读取；不写文件、不自动撤单；
   - 测试以源码/链接审计 + 只读文件字节/时间戳断言证明。

8. **B3-B 的最小实施边界是什么？**
   - 新增 `core_replay.hpp/.cpp` + `core_replay_tests.cpp` + test-only journal builder；
   - 一次读取 + R1 + 解码 + Marker 验证 + 隔离 CoreLoop + 顺序重放 + Decision/Digest 对比 + 结果分类；
   - 不修改 Coordinator/Worker/Writer/Admission/CoreLoop/Journal 线格式；
   - 无新线程、无无界缓存、无 Snapshot、无证书、无发送。

9. **是否存在 R2-B3 实施阻断项？**
   - **无硬阻断**（在当前设计条件下）。
   - 条件性阻断：若要求多记录业务 Batch、要求从文件推断每步 Digest 策略、要求 Input-only 产生 Ready、要求 B3-B 直接覆盖生产 CoreLoop，则 B3-B 必须阻断，先补契约/授权。

10. **是否具备 B3-B 实施条件？**
    - **具备，条件性**：接受第 11.3 的七项前置条件后，可启动 B3-B1/B2/B3/B4；
    - 仍不得进入 R3/R4，不得生成证书/发送资格。

---

## 13. 最终结论

**CONDITIONAL PASS。**

R2-B3A 已完成真实 Journal 记录流、崩溃窗口、确定性重放、Input-only/尾部、ID/序号/去重、ReplayResult、异常/资源安全、B3-B 最小实施边界与测试矩阵的设计。设计以真实生产源码为准，没有把设计假设当作生产保证；所有缺失、冲突和外部不确定性都被显式保留，未转化为 Ready/发送资格。

B3-B 可在第 11.3 节条件下启动；本轮按授权立即暂停，不实现 Replay Engine，不修改生产源码/测试/CMake，不 commit/push/reset/clean。

**最高标准复核：R2-B3 只能重建可由完整业务日志和历史配置确定性证明的内部状态；任何缺失、冲突或外部不确定性都必须显式保留，绝不能自动转化为发送资格。**






