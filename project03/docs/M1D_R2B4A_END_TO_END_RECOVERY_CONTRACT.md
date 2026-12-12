# M1D-R2B4A · 端到端崩溃恢复契约与验收方案设计

日期：2026-12-07（Asia/Tokyo）  
任务编号：`M1D-R2B4A-END-TO-END-RECOVERY-CONTRACT`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：只读核查 + 契约设计 + 验收方案。**本轮不实现生产代码、不新增正式测试、不修改 CMake、不修改 B3B 封板文件、不 commit/push/reset/clean。** 本轮唯一新增文件为本文件。

---

## 0. 结论先行

**R2-B4A 设计结论：CONDITIONAL PASS。**

理由概述：

1. **连接条件存在**：真实 `JournalCoordinator` 能通过 `JournalWorker` / `JournalFile` 产生真实 Journal 文件；R1 Scanner 能以只读独占方式扫描；B1 Codec 能解码；B3B Replay 能以只读方式读取同一文件并重建隔离 `CoreState`。B3B 正式测试已经用真实 `JournalCoordinator` 生成字节并重放，但测试入口是 `replay_journal_bytes`；`replay_journal_file` 尚未被正式测试直接覆盖，且没有“生产者子进程 → 新进程扫描/重放”的端到端测试。B4B 必须补齐这两个证据链。
2. **`StateDigest.core_sequence` 无语义阻断**：Producer 写入、Codec 编解码、Replay 校验、测试断言与文档一致，均定义为“该 `through_event_seq` 对应 `StepResult.core_sequence`”，不是 CoreLoop 累计 `sequence_`；`0` 是合法值，不能解释为“未执行 step”。
3. **ReplayResult 权限边界明确**：只提供内部已验证前缀和只读 `state_view`；`Complete/Partial/Failed` 均不构成 Ready、DispatchEligible、RecoveryCertificate 或发送授权；`state_view` 在 `Failed` 时为空；`external_effects` / `certificate_generated` / `dispatch_gate_touched` 恒为 false。
4. **身份钉扎只实现“可选外部期望值比较”**：`expected_identity`、`expected_config`、`expected_run_id` 是可选的调用方钉扎；当前没有受信身份来源。`WriterEpoch` 固定为 1，`run_id` 固定为 1，`recovery_epoch/loss_generation` 为 0；真实 `WriterEpoch` 轮换、`RecoveryEpoch`、`LossGeneration`、外部对账与证书属于 R3。
5. **30 类窗口已完整设计**：大部分窗口可用现有 C3-E3 子进程机制、`JournalWorkerConfig` 现有 hook 与 test-only `JournalFileIo` 完成；窗口 10/11/12a 的“精确进程内阶段”需要最小 test-only Coordinator checkpoint，或在 B4B 中明确标注为“文件等价、不得声称已精确执行”。
6. **发现一处历史契约表述冲突**：`M1D_R2B0_BUSINESS_JOURNAL_CONTRACT.md` §4 的行 3–5 曾写“Durable、未 ACK / Durable+ACK、未 step / Step 完成、结果未 Journal → 重启重放会应用/重算该输入”；B3B 封板后的默认 `EvidenceStrict` **不应用** Input-only，只有显式 `InternalStateReconstruction` 才应用尾部 Input-only。B4B 必须以 B3B 封板契约为准，不能继承 R2-B0 的默认应用语义。
7. **未发现新增 P0/P1**；存在 P2/P3（见 §12），其中“精确 checkpoint seam”“`replay_journal_file` 未覆盖”“受信身份来源未接入”“进程崩溃不等于掉电持久性”是 B4B 前必须书面接受或补齐的条件。

最终判定：**具备 B4B 独立实施条件，但为 CONDITIONAL PASS**；条件关闭前不得进入 B4B 实施，更不得进入 B4C/R3/R4/R5。

---

## 1. 开始前实际核查

### 1.1 Git 基线

| 项 | 实测值 | 结论 |
|---|---|---|
| 分支 | `main` | 正常 |
| HEAD | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` | 与任务给定封板 commit 相同 |
| annotated tag | `project03-m1d-r2b3b-sealed` | 解析到 `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| origin/main | `104fb5e6c00234ef8901235a72896035804a2c77` | HEAD 领先 origin/main 1 个提交；无落后提交 |
| tracked 修改 | 无 | `git diff --stat` 为空 |
| untracked | `.idea/`、`project03/tests/test_header_compile.cpp` | 与已知残留一致；未删除、未纳入提交 |
| 目标文档 | `project03/docs/M1D_R2B4A_END_TO_END_RECOVERY_CONTRACT.md` 原不存在 | 本轮仅新增本文件 |

**差异说明**：封板 commit 已存在本地，但尚未 push 到 `origin/main`。本轮不 commit、不 push、不 reset、不 clean。历史封板报告中的 `104fb5e…` 是封板 commit 的父提交，不是当前 HEAD；当前 HEAD 为封板 commit 本身。

### 1.2 构建环境

- CMake generator：`Visual Studio 17 2022`，`CMAKE_BUILD_TYPE=Debug`（工作区缓存）。
- 现有构建目录：`project03/build/`，存在 `p03_tests`、`p03_persistence`、`p03_core`、`p03_journal_file_crash_probe`、`p03_journal_commit_crash_probe`、`p03_journal_worker_crash_probe` 等目标产物。
- 本轮**不重复运行**已封板的 700 项测试；只做只读源码与文档核查。

### 1.3 已核查的封板/契约/实现

文档：

- `M1D_R2B3B_FORMAL_SEAL.md`
- `M1D_R2B3B_FINAL_ACCEPTANCE.md`
- `M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md`
- `M1D_R2B3B_REPLAY_ENGINE_REPORT.md`
- `M1D_R2B3A_REPLAY_CONTRACT.md`
- `M1D_R2_CORESTATE_REPLAY_CONTRACT.md`
- `M1D_R2B0_BUSINESS_JOURNAL_CONTRACT.md`
- `M1D_R1_READONLY_JOURNAL_SCAN_REPORT.md`
- `M1D_R2B1_BUSINESS_CODEC_REPORT.md`
- `M1D_R2B2A_JOURNAL_COORDINATOR_REPORT.md`
- `M1D_PHASE_C_C3E_CONTRACT.md`、`M1D_PHASE_C_C3E3_REPORT.md`、`M1D_PHASE_C_C3E_FINAL_ACCEPTANCE.md`
- `M1D_RECOVERY_DISPATCH_DESIGN.md`
- `architecture/V1.1-approved.md` §12.1–§12.6
- `handover_review/PROJECT03_CODEX_HANDOVER/adr/ADR006.md`

源码与测试：

- `include/p03/journal_coordinator.hpp`、`src/journal_coordinator.cpp`
- `include/p03/core_replay.hpp`、`src/core_replay.cpp`
- `include/p03/core.hpp`、`src/core.cpp`
- `src/business_journal_codec.cpp`
- `src/journal_scan.cpp`
- `src/journal_worker.cpp`
- `src/journal_file_win.cpp`
- `tests/core_replay_tests.cpp`
- `tests/journal_worker_crash_probe.cpp`
- `tests/journal_worker_crash_tests.cpp`
- `tests/journal_file_crash_probe.cpp`
- `tests/journal_commit_crash_probe.cpp`

---

## 2. 最高目标与证据分级

R2-B4 的目标不是“证明交易已恢复”，而是建立一套可证明、可执行、可重复的**内部恢复验收规范**。必须把以下五层事实分开：

| 层级 | 事实 | 主要来源 | R2-B4 能证明到什么程度 |
|---|---|---|---|
| L1 | 文件格式可解析 | Header/Batch/Record/Trailer/CRC 解码 | 可以证明“本次只读扫描的字节结构合法” |
| L2 | 连续可信前缀 | R1 `verified prefix` / `complete_bytes` | 可以证明“到某个完整 Batch 尾部的连续字节合法且 identity/epoch 一致” |
| L3 | 业务事务证据完整 | TxInput + TxDecision（+ StateDigest）关联与字段校验 | 可以证明“被 Decision 证明的事务前缀”；没有 Decision 的尾部只能标记未验证 |
| L4 | 内部 CoreState 重建一致 | 隔离 `CoreLoop` 重放 + `canonical_state()` + Decision/Digest 对比 | 可以在完整事务前缀上证明“内部确定性重建一致”；没有 Digest 时只能证明 Decision 级前缀，不能证明 canonical 摘要 |
| L5 | 外部交易状态已对账 | 真实委托/成交/持仓/资金/Certificate | **R2-B4 不证明；必须留给 R3** |

**硬性边界**：

- 新进程能解析完整 Record，不等于能反推出旧进程曾经收到 Owner ACK。
- `FlushFileBuffers` 成功返回，不等于已经验证真实断电后的物理介质持久性。
- `Complete` 只表示“内部业务重放完整”，不表示 Ready/Consistent/DispatchEligible。
- `Partial` 可以暴露前缀 `state_view`，但不得被提升为可接管的生产状态。
- `Failed` 必须 `state_view == nullptr`、`diagnostic_only == true`，不得作为恢复输入。
- R2-B4 只能证明 L1–L4 中实际经过验证的部分，永远不得声称 L5。

---

## 3. 真实 Producer → 文件 → Scanner → Replay 的连接条件

### 3.1 已有连接条件

| 环节 | 真实实现 | 连接事实 |
|---|---|---|
| Producer | `JournalCoordinator` → `JournalWorker` → `JournalWriter` → `JournalFile` | Coordinator 初始化写入 Header（`JournalFile::create_new` 内部写 Header 并 `FlushFileBuffers`），随后写入 RecoveryMarker；每次 `submit` 先写 TxInput，等待 Durable 发布并 Owner ACK，再 `CoreLoop::step`，再写 TxDecision，可选写 StateDigest |
| 文件 | 真实 Win32 文件，`CREATE_NEW` + `FILE_FLAG_WRITE_THROUGH` | Header/Batch/Trailer/CRC 由 C1 格式写出；文件可被后续进程独占只读打开 |
| Scanner | `journal_scan_file` | `GENERIC_READ` + share mode 0；有界读取；返回 verified prefix、tail、first failure；不写、不截断、不修复 |
| Codec | `decode_business_recovery_marker/input/decision/state_digest` | 严格 schema/长度/枚举/trailing 校验；失败返回 `nullopt`，不产生半构造事实 |
| Replay | `replay_journal_file` | 只读 share mode 0；同一 buffer 先 scan 再 decode，避免 scan/decode TOCTOU；构造隔离 `CoreLoop`；不写文件、不发包、不 attach 生产状态 |

### 3.2 已有证据与缺口

**已有证据**：

- B3B 正式测试的 `real_journal()` 辅助函数使用真实 `JournalCoordinator` 生成 Journal 字节（`tests/core_replay_tests.cpp:308-331`），然后调用 `replay_journal_bytes`。
- Replay 48/48、全量 700/700 已在 Debug/Release/MSVC ASan 通过（B3B 封板报告）。
- R1 Scanner 26/26，包含真实只读文件、重复扫描、尾部分类、CRC/identity/epoch/sequence 等。
- C3-E3 8 个子进程崩溃窗口，使用真实 Win32 文件与 `TerminateProcess`，证明“文件可解码 ≠ 已同步/已 ACK”。

**缺口**：

1. `replay_journal_file` 在生产源码中导出，但 `tests/*.cpp` 中没有直接调用；现有 Replay 测试走 `replay_journal_bytes`。B4B 必须用真实文件路径覆盖 `replay_journal_file`。
2. 没有“Producer 子进程写文件 → 父进程/恢复子进程重新打开文件”的端到端测试。B3B 的 `real_journal` 是同进程内写完、读文件、再 `replay_journal_bytes`，不能证明跨进程恢复。
3. 没有 Coordinator 级 crash checkpoint；现有 C3-E3 是 Worker/File 层，不能精确命中“Input ACK 后、Step 前”等 Coordinator 阶段。

### 3.3 重要范围限制

- `CoreLoop` 构造要求 `config.contract.synthetic_fixture == true`（`src/core.cpp:51-52`），`JournalCoordinator::initialize` 也要求 synthetic fixture（`src/journal_coordinator.cpp:336-338`）。因此当前“真实 Producer”是**真实生产代码 + synthetic fixture 配置**，不是真实账户/真实 CTP/真实交易所配置。
- 当前没有“重新打开同一 Journal 继续写”的 Coordinator API；`JournalFile::create_new` 使用 `CREATE_NEW`，同路径已有文件会失败。新进程只能做**只读 Scan/Replay**，不能恢复写入、不能生成新 WriterEpoch、不能续写。
- 因此 B4B 的“新进程恢复”必须定义为：**新进程只读观察 + 内部 Replay**；不是生产接管，不是重新开盘，不是发送恢复。

---

## 4. 三个剩余契约问题的核查结论

### 4.1 `StateDigest.core_sequence`

#### 4.1.1 源码事实

| 环节 | 位置 | 语义 |
|---|---|---|
| Producer 写入 | `src/journal_coordinator.cpp:515-519` | `digest.core_sequence = step_result.core_sequence` |
| Codec 编码 | `src/business_journal_codec.cpp:609-615` | 以 u64 编码 `digest.core_sequence` |
| Codec 解码 | `src/business_journal_codec.cpp:627-631` | 以 u64 解码到 `value.core_sequence` |
| Replay 校验 | `src/core_replay.cpp:532-539` | 与 `last_core_sequence_` 比较；后者来自该 `through_event_seq` 的 `StepResult.core_sequence`（`core_replay.cpp:477`） |
| 测试断言 | `tests/core_replay_tests.cpp:666-690` | 第二个事件的 `StepResult.core_sequence` 为 0；把 Digest 改成 1 必须 `Failed/DigestMismatch`，首字段 `digest.core_sequence` |
| 状态视图 | `include/p03/core_replay.hpp:180-182` | `last_core_sequence()` 暴露最后 `StepResult.core_sequence` |
| 文档 | B3B 报告 §6.2、B3B 修复报告 §7.5、B3A 契约 §0/§4.2 | 均写明“不是 CoreLoop 累计 `sequence_`” |

#### 4.1.2 关键结论

- `StateDigest.core_sequence` 表示该事件的 `StepResult.core_sequence`。
- 它不是 CoreLoop 内部累计 `sequence_`，也不是事件计数。
- `0` 是合法值：`CoreLoop::step` 在 `OutOfOrderTime`、非 critical Reject、`IdExhausted` 等早返回路径上不会执行 `++sequence_`（`src/core.cpp:193-208`），因此 `StepResult.core_sequence` 可以为 0；Digest 记录 0，Replay 必须用 0 与 `last_core_sequence_` 比较。
- 不能把 `0` 解释为“该事件没有 step”或“Digest 缺失”；`ingress_sequence` 仍然推进，Decision 仍然存在。

#### 4.1.3 是否存在阻断

**没有发现源码与已批准 B3B 契约的实质不一致。** 该项不是 B4B 的代码阻断项。

但存在一处**文档滞后**：`M1D_R2B3B_FORMAL_SEAL.md` §8 的 B2A 沿用 P3 第 7 项仍写“StateDigest `core_sequence` 语义（本步序号 vs 累计 core sequence）未定义，R2-B3/B4 前须先明确”，§10 也要求“必须先定义”。而 B3B 实施报告 §6.2、B3B 验收修复报告 §7.5、`core_replay.cpp:532-534` 注释与 `CORE_REPLAY_digest_core_sequence_semantics` 测试都已把它定义为 `StepResult.core_sequence`。这是封板报告中的**陈旧 P3 表述**，不是源码失败。

B4B 处理要求：

- 以 B3B 实施报告/修复报告/源码/测试为权威，记录该 P3 已由后续 B3B 文档关闭；
- 如合同要求“封板文档本身必须无歧义”，B4B 前需取得书面确认或由 B4C 文档修订关闭该陈旧条目；
- 本 B4A 轮次不得修改 B3B 封板文件，因此只记录，不修订。

B4B 必须增加一个明确用例：事件 1 为正常 `ReferenceMark`（core_sequence=1），事件 2 为 `ReferenceMark{0}` 或时间回退输入（core_sequence=0），开启 Digest；断言第二个 Digest 的 `core_sequence==0`、Replay `Complete`、篡改为 1 时 `Failed/DigestMismatch`。这能防止把“累计 sequence”误当 Digest 语义。

#### 4.1.4 剩余 P3

- `canonical_state()` 不包含 `ingress_sequence_`；ingress 只由每条 Decision 分别校验。B4B 不得用 Digest 证明 ingress 完整。
- `ReplayStateView::last_core_sequence()` 对非 critical Reject/OutOfOrderTime 可能为 0；这是 StepResult 语义，不能当作“没有 step”的证据。

### 4.2 ReplayResult 的权限边界

#### 4.2.1 Verified Prefix 的定义

`ReplayResult` 中的“已验证前缀”是：

1. R1 `Clean` 或 `TailIncomplete` 的 `complete_bytes` 以内；
2. 从 Batch 1 / Record 1 的 RecoveryMarker 开始；
3. Batch/Record 连续、CRC/尾标有效、journal identity/writer epoch 一致；
4. 按 Journal 原始顺序处理；
5. 每个业务 `event_seq` 必须严格连续，并有匹配的 TxDecision；可选 StateDigest 必须在其 Decision 之后、下一 Input 之前；
6. 只有 Decision（以及存在时的 Digest）全部匹配，才计入 `decision_verified` / `digest_verified`。

它不是 RecoveryCertificate，不是外部覆盖证明，不是发送许可。

#### 4.2.2 状态语义

| 状态 | 严格含义 | `state_view` | 是否可作为恢复输入 |
|---|---|---|---|
| `EmptyJournal` | 合法 Header、无 Marker；不可重放 | 空 | 否 |
| `MarkerOnly` | Marker 验证通过、无业务记录；初始状态可重建 | 有（初始状态） | 仅初始状态；不是业务恢复 |
| `Complete` | 所有已发现 Input 都有匹配 Decision；无 Input-only、无 TailIncomplete、无 Digest 覆盖缺口、无外部 latch 事实 | 有 | 仅内部重放完整；不是 Ready/发送 |
| `Partial` | 已验证前缀 + 未应用 Input-only / TailIncomplete / 非强制 Digest 混合覆盖 / Marker 外部 latch/loss | 有（前缀） | 仅前缀；不得接管尾部和未验证事实 |
| `Failed` | 完整性/关联/Decision/Digest/配置/资源/扫描失败；包括 `RequireForEveryEvent` 下已应用事件缺少 Digest | **无** | 否；`diagnostic_only=true` |

#### 4.2.3 Input-only

- 默认 `ReplayMode::EvidenceStrict`：**不应用** Input-only；状态停在最后一个 Decision-verified 事件；标记 `input_only_tail=true`、`decision_missing=true`、`input_only_applied=false`；`unverified_event_range={k,k}`；`state_view` 只到 k-1。
- opt-in `ReplayMode::InternalStateReconstruction`：仅当该 Input 是 verified prefix 中最后一个业务事件、event_seq 连续、无 Decision、无覆盖该事件的 Digest、无后续 Input 时，应用一次 `step`；状态 `Partial`，标记 `input_only_applied=true`、`step_outcome_recorded=false`、`input_may_be_unstepped_or_stepped=true`、`needs_external_reconciliation=true`；永不 `Complete`。
- 中间 Input-only、多个尾部 Input-only、Input-only 后出现 Digest：分别 `Failed/DecisionMissing`、`Failed/DecisionMissing`、`Failed/DigestWithoutDecision`；不暴露状态。
- `DigestPolicy::RequireForEveryEvent` + opt-in 已应用 Input-only：必须 `Failed/DigestCoverageGap`；保留计数与缺口位置；`state_view=nullptr`。

#### 4.2.4 Digest 覆盖

- `VerifyWhenPresent`（默认）：Digest 存在则逐字段校验；缺失不单独判失败，但 `digest_absent=true`、`digest_verified=0`、`digest_coverage_complete=false`、`reservation_id_unverified=true`；部分事件有、部分没有 → `digest_coverage_gap=true`，状态 `Partial`。
- `RequireForEveryEvent`：任何已应用事件缺 Digest → `Failed/DigestCoverageGap`；不得被 `Partial` 或 Input-only 掩盖。
- Digest 字段不一致 → `Failed/DigestMismatch`；重复 through event → `Failed/DuplicateRecord`；无 Decision 的 Digest → `Failed/DigestWithoutDecision`；覆盖不连续 → `Failed/DigestCoverageGap`。

#### 4.2.5 暴露条件与不确定性标志

- `state_view` 只在进入 `finalize()` 的 `MarkerOnly/Complete/Partial` 中存在；`EmptyJournal` 与所有 `Failed` 为空。
- `diagnostic_only=true` 只在 `Failed`；表示“仅诊断，不可作 R3 输入”。
- `needs_external_reconciliation` 仅在进入 `finalize()` 后为 true；`EmptyJournal` 和 finalize 前的 `Failed` 为 false，但这些结果没有 `state_view`。
- `durable_ack_not_reconstructible=true`、`external_truth_unverified=true` 在 finalize 后为 true；任何结果都不得据此推断旧进程 ACK/durable 或外部状态。
- `coverage.decisions_complete` 定义为“verified prefix 内所有已发现 Input 都有 verified Decision”；MarkerOnly 无 Input 时为真空真值，不得单独作为“日志或外部完整”的证据。
- `reservation_id_unverified=true` 当 `digest_verified < applied_steps`；没有 Digest 时 Reservation ID 不能被声称为 Decision-verified。

#### 4.2.6 不包含发送授权

`ReplayResult` 没有 Ready/DispatchEligible/Certificate 字段；`external_effects`、`certificate_generated`、`dispatch_gate_touched` 恒为 false；`ReplayStateView` 只读，无 `CoreLoop&`、可变 `CoreState&`、attach/restore/merge、dispatch/send API。**Replay 结果不是 RecoveryCertificate，不包含发送授权。**

### 4.3 身份钉扎

| 身份域 | 当前实现 | 受信来源 | B4B 可用证据 | R3 才能提供 |
|---|---|---|---|---|
| `expected_identity` | 可选比较 Header `journal` 与 `created_writer_epoch`（`core_replay.cpp:249-263`） | **无**；只能由调用方传入 | Harness 从同一 fixture 配置计算 `p03.journal.<instance>` + epoch 1；用于“与期望值一致”而非“来源真实” | 受信 run/account/CTP 身份 |
| `expected_config` | 可选按完整 config 字节比较 Marker config（`core_replay.cpp:322-334`） | **无**；只能由调用方传入 | Harness 从同一 fixture id 构造期望配置；必须显式传入以钉住 | 受信生产配置/合约/账户 |
| `expected_run_id` | 可选比较 Marker `run_id`（`core_replay.cpp:310-315`） | **无**；Coordinator 固定写 1 | Harness 常量 1；只能证明“与测试常量一致” | 真实 run 身份/恢复代次 |
| `WriterEpoch` | Header/Batch 一致；Coordinator 固定 epoch=1 | 文件声明 + 调用方期望 | 只能验证一致性与可选 pin | 新 WriterEpoch、跨重启轮换、旧 epoch 失效 |
| `TradingDay` | `contract.day == anchor.day`；Digest 与 `anchor.day` 比较；DayBoundary 只提出 `next_day` | Marker config/anchor | Harness 配置固定 day；可验证不一致失败 | 真实交易日/跨日恢复证据 |
| `JournalId` | Coordinator 从 `config.instance` 派生 `p03.journal.<instance>`；Header/Batch 一致 | 派生值 + 文件声明 | 可验证派生/一致/可选 pin | 真实账户/日志命名权威 |
| `RecoveryEpoch` / `LossGeneration` | Marker 字段存在；Coordinator 写 0；Replay 只记录非零为外部 latch 事实，不注入，业务事件存在时降为 `Partial` | **无** | 只能用字节构造的测试 fixture 验证“非零事实不被注入” | 真实恢复代次/丢失代次/门闩版本 |

**结论**：

- 当前 Replay 只实现“文件自洽 + 可选期望值比较”，不实现“受信来源认证”。
- B4B 的 `expected_identity/config/run_id` 必须标注为 **harness pins**，不能冒充真实受信身份；固定一个任意测试常量不构成身份来源。
- 未提供 `expected_*` 时，Replay 只能把 Header/Marker 当文件声明事实；自洽的伪造文件在 CRC32 层面仍可能被接受（P2-2）。
- 身份钉扎的完整性、R3 的 RecoveryCertificate、JournaledDispatchGate、真实 CTP 均不在 B4A/B4B 范围。

---

## 5. 必须区分的两个证据域

### 5.1 A. 进程内事实

- Coordinator 状态机阶段：`InputAdmitted`、`InputDurablePublished`、`InputAcknowledged`、`StepApplied`、`DecisionPending`、`DecisionDurable`、`Ready/Faulted/Stopped`。
- `StepExecutionResult` 的逐阶段标志：`input_durable`、`input_acknowledged`、`step_applied`、`decision_durable`、`state_digest_durable`。
- Worker snapshot：`state`、`written`、`durable`、`acknowledged_sequence`、`last_durable`、`last_acknowledged`、`fault`。
- 当时的 `CoreState` / `canonical_state()` / `StepResult`。
- 错误/异常/`Faulted`/`Stopped`。

这些事实在进程崩溃后**不可从文件恢复**；B4B 只能通过子进程在受控 checkpoint 写出的**测试 sidecar** 记录它们。sidecar 是测试证据，不是 Journal 记录，不是 RecoveryCertificate，不得被 R1/Replay 解析，也不得被当作生产信任源。

### 5.2 B. 新进程重新观察的事实

- 文件是否存在、大小、SHA256、最后写入时间。
- Header/Batch/Trailer 是否可解析。
- R1 `JournalScanResult`：status、verified prefix、tail、first failure、complete_bytes。
- Codec 解码结果。
- Replay `ReplayResult`：status、failure、marker、coverage、tail、uncertainty、diagnostics、final canonical size/CRC、state_view。
- `state_view` 中的只读 `CoreState`、config、scope、canonical、last event/core/ingress/time。

### 5.3 ACK 与文件观察的严格区分

C3-E3 已经证明：`durable_published_no_ack` 与 `acked_then_crash` 的文件字节完全相同；ACK 不写入任何持久化字节。B4B 必须保持该事实：

- 新进程**不能**从完整 Record 推出旧进程曾经收到 Owner ACK。
- 新进程**不能**从 `FlushFileBuffers` 成功推出掉电后的物理持久性。
- `ReplayResult.uncertainty.durable_ack_not_reconstructible` 必须为 true；不得用 `Complete` 代替 ACK。
- 对文件等价窗口（例如 Decision 完整但未 Sync vs Decision Durable+ACK），断言必须明确“字节相同、Replay 结果相同、只有 sidecar 能区分进程内阶段”。

### 5.4 进程崩溃 vs 掉电

C3-E3 和 B4B 的崩溃都是 `TerminateProcess` 级进程终止，不是内核崩溃、文件系统崩溃、torn write 或物理掉电。`FILE_FLAG_WRITE_THROUGH` / `FlushFileBuffers` 是 Windows 同步契约证据，不是硬件缓存落盘证明。B4B 不得把进程崩溃测试夸大为“断电恢复证明”。

---

## 6. 端到端崩溃窗口矩阵

### 6.1 基线 Producer 脚本

为避免任意 sleep 和不确定事件，B4B 使用固定 fixture 脚本：

- 配置：`CoreConfig` fixture（`synthetic_fixture=true`），`instance` 每个场景唯一或固定 7；合约 RB/SHFE；交易日 `20261105`；anchor epoch 1；容量小（orders=8、trades=16、quarantine=8）。
- 主脚本（3 个事务，便于矩阵表达）：
  - `k=1`：`ReferenceMark{500}`，`LogicalTime=1000`
  - `k=2`：`SubmitOrder{...}`，`LogicalTime=2000`
  - `k=3`：`WorkingReport{...}`，`LogicalTime=3000`
- 可选 Digest：每个事件一条 StateDigest；`require_state_digest_per_step` 由场景控制。
- 单独 `core_sequence=0` 用例：事件 1 `ReferenceMark{500}`（core_sequence=1），事件 2 `ReferenceMark{0}`（core_sequence=0），开启 Digest；用于 §4.1 语义验证。
- 事件 2 的 `SubmitOrder` 必须在事件 1 提供 mark 后提交；`WorkingReport` 的 `EvidenceHeader` 使用 CoreLoop 生成的 OrderId（由 producer sidecar 记录）。B4B producer 可通过先 step 一次或读取 submit 返回的 `StepResult.order` 来构造后续事件；sidecar 记录该 OrderId，供恢复侧独立期望脚本使用。

### 6.2 符号表

| 符号 | 含义 |
|---|---|
| `H` | Header 的 `FlushFileBuffers` 在子进程内成功返回（进程内事实，不是掉电证明） |
| `M` | RecoveryMarker 完整、durable 发布并 Owner ACK |
| `I_k` | 第 k 个 TxInput 完整、durable 发布并 Owner ACK |
| `D_k` | 第 k 个 TxDecision 完整、durable 发布并 Owner ACK |
| `G_k` | 第 k 个 StateDigest 完整、durable 发布并 Owner ACK |
| `?` | 文件无法证明；只能由 sidecar 或阶段 hook 证明 |
| `—` | 未到达/不适用 |
| `init` | 只有 Marker，event_seq 前缀为空（0） |
| `1..k` | 已验证到第 k 个业务事务 |
| `R1` | `Empty` / `Clean(n)` / `TailIncomplete(n)` / `Corrupt` / `InvalidHeader` / `ReadFailed` 等 |
| `Replay` | `EmptyJournal` / `MarkerOnly` / `Complete` / `Partial` / `Failed/<failure>` |

### 6.3 表 A：窗口、注入与进程内事实

| # | 窗口 | 注入点/方法 | 子进程退出 | 真实文件 | 已确认 Durable Boundary | Owner ACK | Core Step 曾执行 |
|---|---|---|---|---|---|---|---|
| 1 | 文件尚未成功创建 | 自定义 `JournalFileIo::create_new` 返回 `CreateFailed`；或创建后 0 字节 | 是（报告后终止） | 否（不存在）/是（0 字节） | — | — | — |
| 2 | Header 创建后尚未同步 | 自定义 IO 在 Header `write` 返回后、`flush` 前报告；或写部分 Header | 是 | 是 | — | — | — |
| 3 | Header Durable，但 Marker 未开始 | 自定义 IO 在 Header `flush` 成功后报告；此时 Worker/Marker 尚未开始 | 是 | 是 | `H` | — | — |
| 4 | Marker 部分写入 | 自定义 IO 对 Marker Batch 部分写入后报告 | 是 | 是 | — | — | — |
| 5 | Marker 完整但 Durable 状态未知 | 自定义 IO 完整写入 Marker Batch 后、`flush` 前报告 | 是 | 是 | `?`（未确认） | — | — |
| 6 | Marker Durable+ACK | 子进程 `initialize()` 返回成功后写 sidecar/phase，父进程终止 | 是 | 是 | `M` | `M` | — |
| 7 | TxInput Admission 成功但尚未落盘 | `JournalWorkerConfig.after_take_hook` 在第 2 次成功 take（Input）后、append 前报告；Worker 已 take、未 append | 是 | 是（M only） | `M` | `M` | — |
| 8 | TxInput 写入部分 Record | 自定义 IO 对 Input Batch 部分写入后报告 | 是 | 是 | `M` | `M` | — |
| 9 | TxInput 完整写入但尚未 Sync | 自定义 IO 完整写入 Input Batch 后、`flush` 前报告 | 是 | 是 | `M`（I 未确认） | `M` | — |
| 10 | TxInput Durable 发布后、ACK 前 | 10a：现有 `before_durable_publish_hook`（sync 成功、publish 前）；10b：test-only Coordinator checkpoint（publish 后、ACK 前） | 是 | 是 | `M+I`（10a 为 sync 成功未发布；10b 为已发布） | `M` | — |
| 11 | TxInput ACK 后、Core Step 前 | test-only Coordinator checkpoint（input ACK 后、step 前） | 是 | 是 | `M+I` | `M+I` | — |
| 12 | Core Step 后、Decision 编码前 | 12a：test-only Coordinator checkpoint（step 后、encode 前）；12b：现有 `after_take_hook` 在第 3 个 Batch（Decision）take 后、append 前 | 是 | 是 | `M+I` | `M+I` | `k` |
| 13 | Decision 部分写入 | 自定义 IO 对 Decision Batch 部分写入后报告 | 是 | 是 | `M+I` | `M+I` | `k` |
| 14 | Decision 完整写入但 Durable 状态未知 | 自定义 IO 完整写入 Decision Batch 后、`flush` 前报告 | 是 | 是 | `M+I`（D 未确认） | `M+I` | `k` |
| 15 | Decision Durable+ACK | 关闭 Digest：`submit()` 成功返回后报告；开启 Digest：`after_take_hook` 在第 4 次成功 take（Digest）后、append 前报告（此时 Decision 已 ACK） | 是 | 是 | `M+I+D` | `M+I+D` | `k` |
| 16 | StateDigest 部分写入 | 自定义 IO 对 Digest Batch 部分写入后报告 | 是 | 是 | `M+I+D` | `M+I+D` | `k` |
| 17 | StateDigest Durable+ACK | `submit()` 返回且 `state_digest_durable=true` 后报告 | 是 | 是 | `M+I+D+G` | `M+I+D+G` | `k` |
| 18 | Worker Faulted 与 Stop 竞争 | 自定义 IO/`fault_hook` 在 append/sync（Input 或 Decision）触发故障；子进程观察故障后报告并被终止；或走既有 fault/stop 测试 | 是 | 是 | 取决于故障前完整 Batch | 取决于故障前完整 Batch | 取决于故障前事件 |
| 19 | 多事务连续提交后的崩溃 | 3 个完整事务后在选定点（如 D2 ACK 后、I3 前，或 I3 完整未 ACK）崩溃 | 是 | 是 | 到最后一个完整事务 | 到最后一个完整事务 | 到最后一个完整事务 |
| 20 | 文件尾部不完整 | 真实崩溃截断最后的 Batch/record/trailer；或对副本 `truncate_bytes` | 是/否 | 是 | 到最后一个完整 Batch | 到最后一个完整 Batch | 到最后一个完整事件 |
| 21 | 错误 CRC | 复制真实文件，翻转完整 Batch payload/trailer 字节，不修 CRC | 否（生产者已正常退出） | 是（副本） | 不适用/未知 | 不适用/未知 | `?`（不用于恢复声明） |
| 22 | 错误 Journal Identity / WriterEpoch | 复制并改 Header/Batch identity/epoch；重算外层 CRC 使 R1 看到 mismatch；或构造自洽外部 Journal | 否 | 是（副本） | 不适用/未知 | 不适用/未知 | `?` |
| 23 | 业务 event_seq gap/duplicate | 复制并重写 TxInput payload 的 event_seq，重算外层 CRC；或 builder | 否 | 是（副本） | 不适用/未知 | 不适用/未知 | `?` |
| 24 | Decision 与 Input Boundary 冲突 | 复制并改 Decision 的 `input_batch` / `input_last_sequence` / `event_seq`，重算外层 CRC | 否 | 是（副本） | 不适用/未知 | 不适用/未知 | `k`（原生产者） |
| 25 | StateDigest 不匹配 | 复制并改 Digest 的 canonical CRC/size/core_sequence/config_digest/day/anchor，重算外层 CRC | 否 | 是（副本） | 不适用/未知 | 不适用/未知 | `k`（原生产者） |
| 26 | 重启时 Config/Anchor 不匹配 | 生产者用 fixture A；恢复侧传 `expected_config` B；或构造 Marker `contract.day != anchor.day`；或传错 identity/run_id | 否/是 | 是 | 不适用 | 不适用 | `?` |
| 27 | Marker-only | `initialize()` 后正常 `shutdown()`；或 initialize 返回后直接崩溃 | 是/否 | 是 | `M` | `M` | — |
| 28 | 尾部 Input-only | 提交事件 k 后，在 Input Durable/ACK 后、Decision 前崩溃；或截断 Decision | 是 | 是 | `M+I` | `M+I` 或 `M`（文件不可区分） | `?`（可能已 step） |
| 29 | 多个完整事务后出现损坏尾部 | 3 个完整事务后：29a 截断尾部 Batch（TailIncomplete）；29b 破坏最后 Batch CRC（Corrupt） | 否（副本）/是（崩溃） | 是 | 到最后一个完整事务 | 到最后一个完整事务 | 到最后一个完整事务 |
| 30 | 重放至中途失败 | 3 个完整事务；复制并改事件 2 的 Decision 字段或关联字段，重算外层 CRC | 否 | 是（副本） | 不适用 | 不适用 | `k`（原生产者） |

### 6.4 表 B：恢复观察、前缀与断言

| # | R1 预期 | Replay 预期 | 可验证 event_seq 前缀 | 仅保留不确定性 | 文件可改动 | 外部副作用 | 关键断言 |
|---|---|---|---|---|---|---|---|
| 1 | 缺失文件 `ReadFailed`；0 字节 `InvalidHeader` | `Failed/JournalScan` | 无 | 文件是否曾存在；无任何 Journal 事实 | 否；不得创建/修复 | 否 | 无 Marker/业务；无 `state_view`；`diagnostic_only=true`；missing vs 0-byte 区分 |
| 2 | 完整 Header → `Empty`；部分 Header → `InvalidHeader` | `EmptyJournal/MissingMarker`；部分 Header → `Failed/JournalScan` | 无 | Header 可见 ≠ 已同步 | 否；保留部分 Header | 否 | 完整 Header 不得被当作 durable；无 CoreState；部分 Header fail-closed |
| 3 | `Empty` | `EmptyJournal/MissingMarker` | 无 | Header durable 但无 Marker/config | 否 | 否 | 无 Marker 字节；无 `state_view`；identity/epoch 与期望一致 |
| 4 | `TailIncomplete(0)`，`complete_bytes=192` | `Failed/MissingMarker` | 无 | 部分 Marker 不可信；无 config | 否；保留 partial Marker | 否 | 无完整 Marker；无 `state_view`；`diagnostic_only=true` |
| 5 | `Clean(1)` | `MarkerOnly` | `init`（0） | Marker 完整但 sync/ACK 不可证明 | 否 | 否 | 初始 canonical CRC 匹配；无业务；`Complete` 不成立；完整可解析 ≠ durable |
| 6 | `Clean(1)` | `MarkerOnly` | `init`（0） | ACK/durable 为进程内事实；文件与 #5 相同 | 否 | 否 | 字节与 #5 相同；Replay 相同；不得推断 ACK；`durable_ack_not_reconstructible=true` |
| 7 | `Clean(1)`（M only） | `MarkerOnly` | `init`（0） | Input admission 在内存，崩溃丢失 | 否 | 否 | 文件与 #6 相同；无 Input Record；无业务状态 |
| 8 | `TailIncomplete(1)`；`complete_bytes` 到 Marker 尾 | `Partial`（`tail_incomplete=true`） | `init`（0） | 部分 Input 可能曾被接受/写入；无 Decision | 否；保留 partial Input | 否 | 无 Input 记录；`state_view` 仅初始状态；无 `Complete` |
| 9 | `Clean(2)` | `Partial`（严格：Input-only 不应用） | `init`（0） | Input 可能已 sync/ACK/step；文件不可区分 | 否 | 否 | `input_only_tail=true`；`decision_missing=true`；`input_only_applied=false`；无 `Complete` |
| 10 | `Clean(2)` | `Partial`（同 #9） | `init`（0） | 10a/10b 文件相同；publish/ACK 不可重建 | 否 | 否 | 字节与 #9 相同；sidecar 才能区分 10a/10b；不得推断 ACK；无 `Complete` |
| 11 | `Clean(2)` | `Partial`（同 #9） | `init`（0） | ACK 后是否 step 不可从文件证明 | 否 | 否 | sidecar 应显示 `input_acknowledged=true`、`step_applied=false`；无 `Complete`；需要 Coordinator checkpoint |
| 12 | `Clean(2)` | 严格 `Partial`；opt-in `Partial` | 严格 `1..k-1`；opt-in 确定性重建 k（未验证） | 是否 step、Decision 是否存在不可从文件证明 | 否 | 否 | sidecar `step_applied=true`；默认不应用 Input-only；opt-in 标记 `input_only_applied`；无 `Complete` |
| 13 | `TailIncomplete(2)`；`complete_bytes` 到 Input 尾 | `Partial`（同 #12） | `1..k-1`（严格） | partial Decision 内容/durability 未知 | 否；保留 partial Decision | 否 | 无完整 Decision；无 `Complete`；prefix 状态与 #12 相同 |
| 14 | `Clean(3)` | `Complete`（无 Digest） | `1..k` | Decision 未 sync/ACK；canonical 未由 Digest 验证 | 否 | 否 | Decision 全字段匹配；`digest_absent=true`；`digest_coverage_complete=false`；不得推断 ACK |
| 15 | `Clean(3)` | `Complete`（同 #14） | `1..k` | ACK/durable 为进程内事实；文件与 #14 相同 | 否 | 否 | 字节与 #14 相同；Replay 相同；不得推断 ACK；`durable_ack_not_reconstructible=true` |
| 16 | `TailIncomplete(3)`；`complete_bytes` 到 Decision 尾 | `Partial`（`tail_incomplete=true`） | `1..k` | partial Digest 内容/durability 未知；canonical 未验证 | 否；保留 partial Digest | 否 | Decision 已验证；`digest_records=0`；`digest_absent=true`；无 `Complete` |
| 17 | `Clean(4)` | `Complete` | `1..k` | ACK/durable 为进程内事实 | 否 | 否 | Digest 全字段匹配；`digest_verified=k`；`digest_coverage_complete=true`；canonical 匹配；无外部声明 |
| 18 | `Clean` 或 `TailIncomplete`（取决于故障阶段） | prefix `Complete/Partial`；失败尾部不得 `Complete` | 到最后一个完整事务 | fault/stop 顺序、in-flight、ACK 不可重建 | 否 | 否 | 失败 Batch 不得被声明 durable/ACK；Faulted/Stopped 不是恢复点；无外部副作用 |
| 19 | `Clean` 或 `TailIncomplete` | 完整事务 `Complete`；有尾部则 `Partial` | `1..k` | 尾部当前事件；逐事件 ACK/durable；无外部真值 | 否 | 否 | 所有完整事务 Decision 验证；有 Digest 则 Digest 验证；canonical 与期望前缀一致；无未解释尾部的 `Complete` |
| 20 | `TailIncomplete(n)` | `Partial`（`tail_incomplete=true`） | `1..n` | 尾部可能含 Decision/Digest/下一 Input | 原件只读；截断只在副本/自然崩溃 | 否 | 只使用 `complete_bytes`；尾部不解析；无 `Complete`；无尾部状态 |
| 21 | `Corrupt` | `Failed/JournalScan` | 无（Replay 失败；R1 的更早 prefix 仅为扫描事实） | 哪个更早 Batch 曾有效；损坏原因 | 仅副本；不修 CRC | 否 | 无 `state_view`；不得用 R1 prefix 代替 Replay 状态；不得修复 |
| 22 | `IdentityMismatch`/`EpochMismatch`；自洽外部 Journal 可能 `Clean` | 有期望 pin → `Failed/IdentityMismatch`/`EpochMismatch`；未 pin 自洽外部 Journal → 可能 `Complete`/`MarkerOnly`，但**不可信** | 有 pin：无；未 pin：仅文件自洽，不是受信恢复 | 来源/真实性；CRC32 非认证 | 仅副本 | 否 | pin 不一致必须失败；未 pin 不得声称为可信恢复；无外部真值 |
| 23 | `Clean` | `Failed/SequenceGap` 或 `Failed/DuplicateEvent` | 无（Replay 失败） | 业务顺序无效；无恢复状态 | 仅副本 | 否 | R1 可能 Clean，但 Replay 必须失败；无 `Complete`；无 `state_view` |
| 24 | `Clean` | `Failed/DecisionAssociation` 或 `Failed/DecisionMismatch` | 无（Replay 失败） | 事务关联无效；无恢复状态 | 仅副本 | 否 | 首诊断字段指向 boundary/StepResult；不得 `Complete`；无状态 |
| 25 | `Clean` | `Failed/DigestMismatch` | 无（Replay 失败） | 哪一方“正确”不可判定；不自动修复 | 仅副本 | 否 | 首诊断字段与篡改字段一致；无 `state_view`；无修复 |
| 26 | `Clean`（文件本身合法） | `Failed/ConfigMismatch` / `MarkerConfig` / `IdentityMismatch` / `EpochMismatch` | 无（Replay 失败） | 未提供 expected 时使用 Marker 历史 config，不等于当前配置 | 合法文件不改；MarkerConfig 只在副本改 | 否 | 显式 expected 不一致必须失败；不得用当前默认配置替代 Marker；无状态 |
| 27 | `Clean(1)` | `MarkerOnly` | `init`（0） | 无业务；外部真值未验证 | 否 | 否 | 初始 CRC 匹配；`state_view` 初始状态；无 `Complete`；`decisions_complete=true` 是真空真值，不得单独使用 |
| 28 | `Clean(2)` 或 `TailIncomplete(1)` | 严格 `Partial`（不应用）；opt-in `Partial`（应用 k）；严格 Digest + opt-in → `Failed/DigestCoverageGap` | 严格 `1..k-1`；opt-in 重建 k（未验证） | 是否 step、ACK/durable、尾部是否有 Decision 不可证明 | 否 | 否 | 无 `Complete`；严格不应用；opt-in 标记 `input_only_applied`；严格 Digest 失败且无 `state_view` |
| 29 | 29a `TailIncomplete(n)`；29b `Corrupt` | 29a `Partial`（prefix n）；29b `Failed/JournalScan` | 29a `1..n`；29b 无（Replay 失败） | 尾部内容/损坏原因；不自动截断 | 仅副本；原件不修 | 否 | 29a 只用完整前缀；29b 即使 R1 有更早 prefix 也不得作为 Replay 状态；无修复 |
| 30 | `Clean` | `Failed/DecisionMismatch`（或 `DecisionAssociation`）在事件 k | 无（Replay 失败；仅保留 `decision_verified=k-1` 计数） | k 及之后不可恢复；prefix 计数不是状态 | 仅副本 | 否 | `state_view=nullptr`；首诊断 event_seq=k；`diagnostic_only=true`；无发送/修复 |

### 6.5 关键窗口说明

- **#1/#2**：文件尚未创建或 Header 未同步时，R1 只能给出 `ReadFailed`/`InvalidHeader`/`Empty`。Header 完整可见不等于 `FlushFileBuffers` 已成功，更不等于掉电持久。B4B 必须用自定义 IO 的 phase 证明注入点，而不是用文件大小猜测。
- **#3/#4/#5**：Header durable 但 Marker 未开始时，Replay 只能是 `EmptyJournal`；Marker 部分写入时 Replay 是 `Failed/MissingMarker`，不是 `Partial`；Marker 完整未 sync 时 Replay 是 `MarkerOnly`。三种结果不能混用。
- **#8/#13/#16**：部分写入的 Batch 不属于 verified prefix；R1 的 `TailIncomplete` 保留完整前缀，Replay 只用 `complete_bytes`。partial Record 的字节不得被解码为业务事实。
- **#9/#10/#11/#28**：文件都可能是 `M+I`，Replay 都可能是 `Partial` Input-only；区别只在进程内是否 Durable/ACK/Step。默认 `EvidenceStrict` 不应用 Input-only；opt-in 只做确定性重建。B4B 必须用 sidecar 标注进程内阶段，并明确文件无法区分。
- **#14/#15**：文件都是 `M+I+D`，Replay 都可能 `Complete`（无 Digest）；区别只在进程内 Durable/ACK。必须断言字节相同、Replay 结果相同、ACK 不可重建。
- **#16/#17**：partial Digest 不计数；完整 Digest 才允许 `digest_verified`。`Complete` 只有在 Digest 覆盖完整且无尾部/Input-only 时才成立。
- **#18**：Faulted/Stop 竞争是生命周期事实，不是恢复点；只以文件完整前缀为准，失败 Batch 不得声明 durable/ACK。
- **#21/#29b**：CRC 损坏即使发生在最终尾部，R1 通常给 `Corrupt`（不是 `Truncated`），Replay 直接 `Failed/JournalScan`，不会使用更早 prefix 作为 `state_view`。只有结构截断（`Truncated`）才是 `TailIncomplete` 并允许 prefix replay。
- **#22**：自洽的外部 Journal 在未 pin 时可能被 Replay 接受为文件事实；这不是“可信恢复”。B4B 的验收用例必须显式传 `expected_identity`/`expected_config`/`expected_run_id`，未 pin 路径只作为负向证据。
- **#26**：没有 `expected_config` 时，Replay 使用 Marker 的历史 config，而不是当前进程默认 config；这正确但**不等于**当前生产配置。B4B 必须区分“历史配置重建”与“当前配置匹配”。
- **#30**：中途失败时 `coverage.applied_steps`/`decision_verified` 可能保留前缀计数，但 `state_view=nullptr`；这些计数只用于定位，不得作为可恢复状态。

### 6.6 窗口分类

| 组 | 窗口 | 证据性质 |
|---|---|---|
| A. 文件/Header 前 | 1–2 | 无 Marker，无业务；只能证明不可恢复 |
| B. Marker | 3–6 | Marker-only / MissingMarker；初始状态或不可重放 |
| C. Input 写入/持久化 | 7–11 | Input-only 尾部；默认只证明 prefix，opt-in 只做确定性重建 |
| D. Step/Decision | 12–15 | Decision 部分/完整；无 Digest 时只能证明 Decision 级前缀 |
| E. Digest | 16–17 | Digest 部分/完整；完整时才验证 canonical |
| F. 生命周期竞争 | 18 | Fault/Stop 不是恢复点；只信完整前缀 |
| G. 多事务/尾部 | 19–20 | 完整事务前缀 + 尾部；TailIncomplete 用 prefix |
| H. 损坏/身份/序列/关联/Digest/配置 | 21–26 | 硬失败；Replay 不暴露状态 |
| I. 边界状态 | 27–30 | Marker-only、Input-only、损坏尾部、中途失败 |

---

## 7. 预期状态一致性

### 7.1 完整事务

对每个 Decision-verified 事件，B4B 必须比较以下内容；有 Digest 时还必须比较 Digest 覆盖的 canonical。

| 对象 | 比较来源 | 断言 |
|---|---|---|
| OMS Orders / Client Orders | `ReplayStateView::state().orders`、`client_orders` | 与独立期望 CoreLoop 或 producer sidecar 一致；OrderId/状态/数量/价格/策略一致 |
| Risk 相关状态 | `state().risk_deficit`、`mode`、`positions`、`orders`、`executions`、`funds`；`canonical_state()` | 风险相关字段一致；不声称 `RiskEngine` 内部缓存逐字段相等（它是纯派生计算） |
| Funds | `state().funds`（resources/view/observation） | 资源、预算、观测一致；外部观测只代表记录证据 |
| Position | `state().positions`（booked/frozen） | 四桶 booked/frozen 一致 |
| ID 分配 | `canonical_state()` 的 `|ids:` 段；Decision 的 Order/Command/Cancel ID | next serial/exhausted 与 StepResult 一致；Reservation 仅由 canonical/Digest 覆盖 |
| Core Sequence | `state_view->last_core_sequence()`；每条 Decision 的 `StepResult.core_sequence`；canonical 的累计 `sequence_` | 逐事件 StepResult 一致；不得把累计 `sequence_` 当作 Digest `core_sequence` |
| Ingress Sequence | `state_view->last_ingress_sequence()`；每条 Decision 的 `ingress_sequence` | 逐事件一致；ingress 不在 canonical，不能由 Digest 单独证明 |
| TradingDay | `state().proposed_day`、`config().anchor.day`、`scope().day`、Digest `trading_day` | 与 anchor 一致；DayBoundary 不自动跨日 |
| canonical_state | `state_view->canonical_state()` | 与独立期望 CoreLoop 的 canonical 逐字节一致（同一编译器/STL/构建配置）；同时比较 `final_canonical_size/crc32` |
| StepResult | 每条 Decision 全字段 | `error/applied/admission/command/core_sequence/ingress_sequence/order/cancel` 全一致 |
| StateDigest | 每条 Digest 全字段 | `through_event_seq/core_sequence/canonical_size/canonical_crc32/config_digest/trading_day/anchor_epoch` 全一致 |
| last event/logical time | `state_view->last_event_seq()`、`last_logical_time()` | 与最后一个已验证事件一致 |

**独立性要求**：期望状态必须来自以下之一，且要在报告中标注来源：

1. **producer sidecar**：子进程在崩溃前写出的 `canonical_state`/StepResult/阶段标志；这是旧进程在 checkpoint 的测试证据，不是 Journal 事实。
2. **expected-from-script**：恢复侧用同一 fixture 配置和事件脚本独立构造 `CoreLoop` 并 step；这是“确定性期望”，不是旧进程内存。
3. **Digest/Decision 记录**：Journal 内已有证据；Replay 已逐字段比较。

不得把“Replay 自己重放得到的状态”同时当作期望值和被测值；必须至少有一个独立来源（sidecar 或 expected-from-script）。

### 7.2 Input-only

- 默认 `EvidenceStrict`：只比较 `1..k-1` 前缀；`state_view` 的 canonical 必须等于独立期望 CoreLoop 在 k-1 个事件后的 canonical。尾部 Input k 只记录 `unverified_event_range`、`input_only_tail`、`decision_missing`，不比较业务状态。
- opt-in `InternalStateReconstruction`：可以比较 `1..k` 的 canonical 与 expected-from-script，但必须同时断言：
  - `input_only_applied=true`；
  - `decision_verified` 仍只到 k-1；
  - `step_outcome_recorded=false`；
  - `input_may_be_unstepped_or_stepped=true`；
  - `status=Partial`；
  - 不得声称旧进程“确实执行过 step”或“确实收到 ACK”。
- 严格 Digest + opt-in：`Failed/DigestCoverageGap`，`state_view=nullptr`；不得比较可接管状态。

### 7.3 失败/冲突

- Replay 必须 `Failed`（或正式契约规定的受限结果），不得返回可接管生产 `CoreState`。
- `state_view == nullptr`、`diagnostic_only == true`。
- 不得修改原始 Journal；不得自动截断/修复/重写 CRC。
- 不得自动尝试外部发送、撤单、补单、重放旧意图。
- `coverage` 中的前缀计数只能用于定位，不得作为状态。

### 7.4 canonical 比较的构建边界

`canonical_state()` 是实现定义的 `ostringstream` 字符串（`src/core.cpp:481-525`），B3B 已把跨编译器/跨平台逐字节一致性列为 P2。B4B 只能在同一编译器/STL/构建配置内逐字节比较；跨 Debug/Release/ASan 时，producer 与 recovery 必须在同一配置中成对生成/读取。不得把跨编译器 canonical 差异当作业务分歧，也不得把同构建的 canonical 一致夸大为外部真实性。

---

## 8. 崩溃测试实施策略

### 8.1 最小双进程 Harness

推荐三进程结构：

1. **测试驱动器**：`p03_tests` 中的 `R2B4A_*` 用例，负责创建唯一临时目录、启动 producer、等待 phase、终止、启动 recovery、比较结果。
2. **Producer 子进程**：`p03_r2b4a_producer.exe`，链接 `p03_persistence` + `p03_core`，使用真实 `JournalCoordinator` / `JournalWorker` / `JournalFile`。
3. **Recovery 子进程**：`p03_r2b4a_recovery.exe`，链接 `p03_persistence` + `p03_core`，只读打开同一 Journal，执行 `journal_scan_file` + `replay_journal_file`，输出结构化结果。

Recovery 子进程不是必须；测试驱动器本身相对 producer 已是新进程。但独立 recovery 可强化“没有借用旧进程内存”、便于 ASan 子进程隔离和证据收集。

### 8.2 Producer 参数与配置

命令行参数（示例）：

```text
p03_r2b4a_producer.exe \
  --journal <unique-temp-path> \
  --scenario <window-name> \
  --fixture <fixture-id> \
  --phase <phase-token-path> \
  --sidecar <sidecar-path> \
  --digest <0|1>
```

- `--fixture` 选择确定性 `CoreConfig`；producer 与 recovery 使用**同一份编译进测试可执行文件的 fixture 构造函数**，避免从 Journal 反向读取期望配置。
- `--scenario` 选择事件脚本、crash checkpoint、是否注入故障。
- `--journal` 必须是唯一路径；父进程先确认不存在；producer 用 `CREATE_NEW` 创建。
- `--phase` 是崩溃检查点 token 文件；producer 写入 token 后 `Sleep(INFINITE)`，等待父进程终止。
- `--sidecar` 是 producer 在 checkpoint 前写出的测试证据（阶段标志、`canonical_state`、`StepResult`、last boundary）；它**不是** Journal 记录，不得被 recovery 解析。
- `--digest` 控制 `CoordinatorConfig.require_state_digest_per_step`。

### 8.3 故障注入点

优先复用 C3-E3 机制与现有 seam，不新增永久生产线程：

| 层 | 机制 | 可命中窗口 |
|---|---|---|
| `JournalFileIo` | test-only 自定义 IO：`create_new` 失败、Header/Batch 部分写、完整写后不 flush、flush 后报告 | 1–5、8–9、13–14、16 |
| `JournalWorkerConfig` | `before_take_hook`、`after_take_hook`、`before_durable_publish_hook`、`fault_hook`、`publish_prepare_hook` | 7、10a、12b、15（Digest 前）、18 |
| Coordinator checkpoint | 可选 test-only `after_input_ack`、`after_step`、`after_durable_publish`、`after_decision_ack`、`after_digest_ack`；默认空、无行为变化 | 10b、11、12a、15/17 精确阶段 |
| 字节级 fixture | 复制真实 Journal 后改 CRC/identity/event_seq/Decision/Digest；或 builder | 21–26、29、30 |

**Coordinator checkpoint 的授权边界**：

- 优先使用现有 `JournalWorkerConfig` hook 与 `JournalFileIo`，不修改生产源码。
- 如果 B4B 要求精确证明窗口 10b/11/12a，必须获得对最小 test-only checkpoint 的显式授权；推荐默认空 `std::function` 字段，放在 `CoordinatorConfig` 或 `P03_TESTING` 条件编译中，禁止改变生产状态机、写序、ACK 语义。
- 如果未获授权，B4B 只能把 10/11/12a 标为“文件等价窗口”，用现有 hook 测试其文件结果，**不得声称已精确执行该进程内阶段**。

### 8.4 受控终止与退出码

- 父进程轮询 phase 文件（10ms 间隔，带 15s deadline），观察到期望 token 后调用 `TerminateProcess(hProcess, 0xC3E0)`，再 `WaitForSingleObject(..., 5000)`，用 `GetExitCodeProcess` 确认 `0xC3E0`。
- 子进程不调用 `stop()`/`join()`，不做正常析构/Close；这是进程级强制终止，不是内核/掉电崩溃。
- 超时、phase 不匹配、子进程提前退出、退出码不符：测试失败，不跳过。
- `CreateProcessW` 使用 `CREATE_NO_WINDOW`，`bInheritHandles=FALSE`，避免句柄继承。

### 8.5 恢复阶段

- 父进程在 producer 退出后，才启动 recovery 或自己打开文件。
- Recovery 使用 `journal_scan_file`（GENERIC_READ + share 0）和 `replay_journal_file`（GENERIC_READ + share 0，同一 buffer scan/decode）。
- 如果使用独立 recovery 子进程，父进程比较：
  - producer sidecar（进程内阶段/期望状态）；
  - recovery 输出（R1/Replay 结构化结果）；
  - 原始文件 SHA256（recovery 前后不变）；
  - 退出码/日志/超时。
- 不允许 recovery 读取 producer 进程内存、共享内存、未落盘队列或 sidecar 以外的进程内状态。

### 8.6 资源、超时与污染控制

| 项 | 限制 |
|---|---|
| 单场景 Journal 上限 | 8 MiB（生产默认 64 MiB；测试用 `JournalScanLimits.max_file_bytes` 收紧） |
| 单场景事件数 | 主脚本 3–8 个；all-16 用例可到 16 个 |
| Batch/Record 上限 | 沿用 `journal_max_batch_bytes`/`journal_max_record_payload`/`journal_max_records_per_batch`；不扩大 |
| 子进程数 | 同一时刻最多 1 个 producer + 1 个 recovery；crash 用例 `RUN_SERIAL` |
| phase 等待 | 15 s |
| terminate 等待 | 5 s |
| 单场景总时限 | 60 s；CTest `TIMEOUT 120` |
| 临时目录 | `%TEMP%\p03_r2b4a\<run-id>\<case>\`；成功清理，失败保留证据 |
| 内存预算 | 每个子进程 ≤ 256 MiB；CoreState 受 `CoreConfig::capacity` 约束；诊断 16 条；无无界缓存 |
| 队列 | Worker capacity 8、max_pending 9、单 in-flight；Coordinator 同步提交，不堆积 |
| 故障注入次数 | 每个子进程 1 次崩溃/故障；矩阵 ≤ 30 次崩溃 + ≤ 10 次变异；B4C 可重复 3 次，不做长期 Soak |

### 8.7 确定性与防优化

- 故障点位于虚函数 `JournalFileIo` 或 `std::function` hook 中，并由真实文件写入/phase 文件产生可观察副作用；不得依赖 `if (false)`、编译期常量或会被优化删除的空循环。
- phase token 写入后 `flush`/`close`，再 `Sleep(INFINITE)`；父进程以 token 为检查点证据。
- 不使用任意 `sleep` 来“等状态”；父进程只轮询 phase，子进程只用 `Sleep(INFINITE)` 等待终止。
- Debug/Release/ASan 分别构建 producer/recovery；同一配置内成对运行；不得用 Debug producer 配 Release recovery 做 canonical 逐字节比较。
- 测试不得修改全局进程状态、共享临时文件、其他场景目录；每个场景独立 temp dir、独立 journal identity/instance、独立 phase/sidecar。

---

## 9. 零外部发送证明

### 9.1 结构性证明

- Producer 只链接 `p03_persistence` + `p03_core`；Recovery 只链接 `p03_persistence` + `p03_core`；**不链接 `p03_localsim`、CTP/SDK/socket/网络库**。
- `JournalCoordinator` 不持有 `LocalAdapterSession`、DispatchGate、CTP 或发送队列；`CoreLoop` 的 `RequestFutureOperation(SendOrder)` 返回 `NotImplemented`，`SendState::NotImplemented`。
- Replay 无 Send/CTP/socket/Dispatch API；`external_effects`、`certificate_generated`、`dispatch_gate_touched` 恒为 false；`ReplayStateView` 只读。
- Recovery 只以 `GENERIC_READ` + share 0 打开 Journal；不写、不截断、不修复、不删除。

### 9.2 运行时证明

- 当前没有发送 API 可计数；B4B 不得伪造“运行时零发送计数器”。零发送是**结构性证明**：链接边界 + 源码审计 + 结果标志。
- Recovery 前后对原始 Journal 做 SHA256；必须相同。
- Recovery 只允许在 Journal 目录之外写自己的日志/结果文件；不得在 Journal 目录创建/修改任何文件。
- 如果未来 B4B 链接了任何可发送库，或引入 Gate/Certificate/Adapter 符号，测试必须失败。

### 9.3 边界

零发送证明只对当前代码与当前链接边界成立；它不证明未来新增发送路径的安全性，也不证明外部交易状态。旧意图“不会自动重发”的原因是**没有发送路径**，不是 Replay 结果中的某个布尔值。

---

## 10. Input-only 与 Digest 覆盖缺口处理

| 场景 | 默认 `EvidenceStrict` | opt-in `InternalStateReconstruction` | `RequireForEveryEvent` |
|---|---|---|---|
| 尾部 Input-only（最后业务事件） | 不应用；`Partial`；prefix `1..k-1` | 应用一次；`Partial`；`input_only_applied=true`；`step_outcome_recorded=false`；prefix 可到 k 但未验证 | opt-in 已应用且缺 Digest → `Failed/DigestCoverageGap`；`state_view=nullptr` |
| 中间 Input-only | `Failed/DecisionMissing`；无状态 | 同左（只允许尾部） | 同左 |
| 多个尾部 Input-only | 第二个 Input 到达处 `Failed/DecisionMissing` | 同左 | 同左 |
| Input-only 后出现 Digest | `Failed/DigestWithoutDecision` | 同左 | 同左 |
| Digest 全程缺失 | `Complete`（若所有事务有 Decision、无尾部）；`digest_absent=true`；canonical 未验证 | `Partial`（若应用 Input-only）；否则同上 | `Failed/DigestCoverageGap` |
| Digest 部分覆盖 | `Partial`；`digest_coverage_gap=true`；canonical 只对已覆盖事件验证 | 同左 | `Failed/DigestCoverageGap` |
| Digest 字段/CRC 不匹配 | `Failed/DigestMismatch`；无状态 | 同左 | 同左 |
| Digest 部分写入（R1 TailIncomplete） | `Partial`；partial Digest 不计数；Decision 可验证 | 同左 | 若已应用事件缺 Digest → `Failed/DigestCoverageGap` |

**B4B 断言要求**：

- 不得把 `Complete` + `digest_absent=true` 说成“canonical 已验证”。
- 不得把 `Partial` + `state_view` 说成“可接管状态”。
- 不得把 opt-in Input-only 的 `input_only_applied=true` 说成“旧进程已 step 或已 ACK”。
- 不得把 `decisions_complete=true`（MarkerOnly 真空真值）单独当作完整证据。
- 严格 Digest 缺口必须 `Failed` 且无 `state_view`。

---

## 11. 资源与可靠性设计限制

- 每个测试最大 Journal：8 MiB；事件数 ≤ 16；Batch 数 ≤ 32；不构造无界长日志。
- 单次运行最长：60 s；CTest 超时 120 s；phase 等待 15 s；terminate 等待 5 s。
- 子进程数：最多 2 个同时（producer + recovery）；crash 用例 `RUN_SERIAL`，不并行共享 identity/路径。
- 临时目录：每个场景唯一；成功删除；失败保留 `phase`/`sidecar`/`journal`/`recovery.log` 以便复核。
- 内存预算：每子进程 ≤ 256 MiB；Journal ≤ 8 MiB；Replay 诊断固定 16；CoreState 受 capacity 约束。
- 排队容量：Worker capacity 8；max_pending 9；单 in-flight；Coordinator 同步提交，不制造队列堆积。
- 故障注入次数：每子进程 1 次；矩阵 ≤ 30 次 crash + ≤ 10 次 mutation；B4C 可重复 3 次验证确定性；不做长期 Soak。
- 不允许为测试新增永久生产线程；不允许扩大 Journal 文件格式；不允许修改已封板 Writer/Worker 语义。

---

## 12. 风险判断

### 12.1 P0（任一出现即停止）

| # | 风险 | 当前状态 | B4B 门禁 |
|---|---|---|---|
| P0-1 | Replay 失败仍允许生产发送 | 当前无发送路径；`ReplayResult` 无 Ready/Dispatch/Certificate | 链接/源码审计；任何发送/Gate/Certificate 符号出现即停止 |
| P0-2 | 错身份数据被接受为可信恢复 | 未 pin 时 Replay 只接受文件自洽事实；不声称真实来源 | 所有验收用例显式传 `expected_*`；未 pin 只能作负向证据；不得声称受信恢复 |
| P0-3 | 旧交易意图被自动重发 | Replay 无发送 API；Coordinator 无 Adapter/Gate | 链接边界审计；任何旧意图重发路径即停止 |

### 12.2 P1（B4B 必须验证关闭）

| # | 风险 | 当前实现/证据 | B4B 断言 |
|---|---|---|---|
| P1-1 | 未 Durable 的业务输入错误地进入 Step | Coordinator 顺序：Input durable→ACK→step；默认 Replay 不应用 Input-only | sidecar 标志 + 窗口 7–11；任何 step-before-ACK 即失败 |
| P1-2 | 事务关联错误却仍判 Complete | `DecisionAssociation`/`DecisionMismatch` 立即 Failed | 窗口 24/30；不得 Complete |
| P1-3 | `DigestCoverageGap` 仍可绕过强制策略 | B3B P2-1 已修复；opt-in Input-only + strict → Failed | 窗口 28/§10；`state_view=nullptr` |
| P1-4 | 真实进程崩溃后恢复出错误 CoreState | Replay 逐字段 Decision/Digest + canonical 对比 | 完整事务窗口 + sidecar/expected；任何 canonical/state 不一致即失败 |
| P1-5 | 部分状态被误提升为可接管状态 | `Failed` state_view null；`Partial` 只读前缀 | 所有 Failed/Partial 断言；不得 attach/restore/send |

### 12.3 P2（非阻断，但必须书面接受）

1. 进程崩溃 ≠ 物理掉电；`FlushFileBuffers` 成功 ≠ 硬件落盘。
2. 受信身份来源未接入；`expected_*` 只是调用方 pin；R3 前不得声称外部真实性。
3. 未执行长期 Soak/TSan；B3B/C3-E 环境无 TSan。
4. 未制定完整恢复耗时 SLA；全量重放随事件数增长，无 Snapshot。
5. CRC32 非密码学认证；自洽伪造文件可能被未 pin 的 Replay 接受。
6. `canonical_state()` 实现定义；跨编译器/平台不保证逐字节一致。
7. 当前 Coordinator/CoreLoop 只接受 synthetic fixture；不是真实账户/CTP 配置。
8. 真实外部交易状态、RecoveryCertificate、JournaledDispatchGate、CTP 均未实现。

### 12.4 P3（B4B 前复核/处置）

1. 窗口 10b/11/12a 的精确 Coordinator checkpoint 尚未实现；需 test-only seam 或文件等价分组声明。
2. `replay_journal_file` 尚无正式测试直接覆盖。
3. `M1D_R2B3B_FORMAL_SEAL.md` §8/§10 仍保留“core_sequence 未定义”的陈旧 P3 表述；需书面确认 B3B 报告/源码/测试的定义已关闭该条，或在 B4C 文档修订中关闭。
4. R2-B0 §4 行 3–5 的“重启重放会应用/重算”与 B3B 默认 `EvidenceStrict` 不一致；B3B 封板契约为准。
5. `decisions_complete` 真空真值需在 B4B 断言中避免单独使用。
6. `needs_external_reconciliation`/`durable_ack_not_reconstructible` 非所有分支恒真；断言需匹配分支。
7. Marker `config_digest` 是派生值；不是独立认证源。
8. `DecisionGap` 保留未触发；实际多个尾部 Input-only 返回 `DecisionMissing`。
9. `CoreLoop` 构造/step 的 `bad_alloc` 分类精度问题（B3B P3-5）。
10. Allocation seam 只在 execute 起点；mid-replay `bad_alloc` 未实际注入。
11. Coordinator 等待期间阻塞 `snapshot/shutdown`；harness 不得并发查询子进程。
12. `shutdown()` 失败未写入 `last_error_`；不影响 crash 矩阵，但需记录。
13. Decision/Digest ACK 失败缺少确定性注入 seam；相关窗口只能做字节级/故障后文件观察。

---

## 13. R2-B4B / R2-B4C 分阶段方案

### 13.1 R2-B4B（最小实施）

**目标**：真实生产 Journal + 子进程崩溃 + 新进程 Scanner/Replay + 核心窗口矩阵 + 状态前缀对比。

**允许修改**：

- 新增 test-only producer/recovery probe 可执行文件。
- 新增 `R2B4A_*` 测试（建议命名 `R2B4A_` 前缀）与 CMake 注册/依赖/测试属性。
- 在测试文件中使用现有 `JournalWorkerConfig` hook 与自定义 `JournalFileIo`。
- 如需精确窗口 10b/11/12a：仅允许最小 test-only Coordinator checkpoint（默认空、无生产行为变化），且需单独授权与独立审查；否则明确标注为文件等价窗口。
- 不修改 Journal 线格式、Writer/Worker 语义、CoreLoop/OMS/Risk/Funds 业务语义、V1.1/ADR、PROJECT 01。
- 不实现 Snapshot/RecoveryCertificate/JournaledDispatchGate/CTP。

**完成门禁**：

1. `replay_journal_file` 在真实文件路径上被直接覆盖；Producer→新进程→R1→Replay 全链路成功。
2. 30 类窗口全部有结果；精确 checkpoint 不可用的窗口必须标注“文件等价”，不得虚假声称。
3. 完整事务窗口：Decision 全字段、Digest 全字段、canonical/state/IDs/sequence/day 与 sidecar 或 expected-from-script 一致。
4. Input-only 窗口：默认不应用；opt-in 只尾部一次；strict Digest 失败且无 state_view。
5. 失败/冲突窗口：Failed、state_view null、diagnostic_only、无修复、无发送。
6. 原始 Journal 在 recovery 前后 SHA256 不变；recovery 只读。
7. 链接审计：producer/recovery 不链接 `p03_localsim`/CTP/socket；无发送/Gate/Certificate 符号；结果标志 false。
8. 超时/进程/句柄/临时目录全部有界；无任意 sleep；phase 不匹配即失败。
9. Debug/Release/MSVC ASan 至少各跑一次矩阵；无 P0/P1；ASan 无报告。
10. 不进入 R3/R4/R5；不宣称外部恢复/掉电安全。

### 13.2 R2-B4C（独立复核）

**目标**：独立故障矩阵审查、重复执行与资源收敛、三配置全量、覆盖缺口与最终验收。

**允许修改**：

- 测试/文档/脚本/证据目录；不改生产源码（除非发现 P0/P1 且另行授权）。
- 可重复运行矩阵（建议 3 次），检查确定性、超时、句柄/临时目录收敛。
- 可运行 Debug/Release/MSVC ASan 全量 CTest；TSan 不可用则如实记录。
- 不实现 Snapshot/Certificate/Gate/CTP；不进入 R3/R4/R5。

**完成门禁**：

1. 独立审查 30 窗口映射、断言与证据；不得只复述 B4B 报告。
2. 重复执行结果一致；无 flaky；无句柄/临时目录/内存增长。
3. Debug/Release/ASan 全量与聚焦矩阵通过；无 P0/P1；ASan 无报告。
4. 明确 P2/P3 与未覆盖范围（掉电、TSan、Soak、SLA、真实 CTP、外部对账）。
5. 最终结论只能是 PASS / CONDITIONAL PASS / FAIL；不得自动进入下一阶段。

---

## 14. 交付问题回答

1. **真实 Producer → 文件 → Scanner → Replay 是否具备连接条件？**  
   具备 API/数据层连接条件：Coordinator 产生真实文件，R1/Replay 可只读读取，B3B 已用真实 Coordinator 字节重放。缺口是 `replay_journal_file` 未直接测试、没有跨进程 producer→new-process 测试；B4B 必须补齐。

2. **30 类崩溃/异常窗口如何分类？**  
   按 §6.6 分为 A–I 九组：文件/Header、Marker、Input 持久化、Step/Decision、Digest、生命周期竞争、多事务/尾部、损坏/身份/序列/关联/Digest/配置、边界状态。每类在 §6.3/§6.4 给出注入、进程内事实、R1、Replay、前缀、不确定性与断言。

3. **哪些窗口能证明完整内部状态恢复？**  
   在“所有已发现事务都有 verified Decision，且有完整 Digest 覆盖（或独立 sidecar/expected canonical），且无 Input-only/TailIncomplete/latch”时，Replay `Complete` 可证明前缀内部状态；最强是 #17 和 #19/#20/#29a 的完整前缀。只有 Decision 没有 Digest 的 #14/#15 只能证明 Decision 级业务前缀，不能证明 canonical 摘要。Marker-only #27 只证明初始状态。

4. **哪些窗口只能证明完整业务前缀？**  
   Input-only/TailIncomplete/partial Digest/Marker-only： #7–#13、#16、#20、#27、#28、#29a。默认 `EvidenceStrict` 只到最后一个 Decision-verified 事件；opt-in 内部重建只是确定性重建，不是旧进程事实，也不是可接管状态。

5. **如何区分旧进程 ACK 与新进程文件观察？**  
   ACK 不持久化；C3-E3 已证明 ACK/无 ACK 文件字节相同。B4B 用 producer sidecar 标注进程内 ACK，用新进程 R1/Replay 观察文件；断言 `durable_ack_not_reconstructible=true`，并对 #14/#15、#9/#10/#11 断言字节相同、Replay 相同、只有 sidecar 能区分。不得从 `Complete` 推断 ACK。

6. **如何构造真实双进程测试？**  
   测试驱动器启动 producer 子进程（真实 Coordinator + Worker + File），用 phase 文件确定 checkpoint，`TerminateProcess(0xC3E0)` 并等待退出；随后启动 recovery 子进程（或测试进程自身）只读 `journal_scan_file` + `replay_journal_file`；比较 sidecar、R1/Replay、原始文件 SHA256。独立 recovery 子进程、无共享内存、唯一 temp dir、phase 超时、句柄 RAII。

7. **如何证明零外部发送？**  
   结构性证明：producer/recovery 只链接 `p03_persistence` + `p03_core`，不链接 `p03_localsim`/CTP/socket；无 Send/Gate/Certificate/Adapter 符号；`external_effects` 等恒 false；Journal 只读且 SHA256 前后不变。当前没有运行时发送计数器，不得伪造；零发送是链接/源码边界证明。

8. **如何处理 Input-only 和 Digest 覆盖缺口？**  
   默认严格：不应用 Input-only，只暴露 prefix，`Partial`，标记 `input_only_tail/decision_missing`；opt-in 只允许尾部一次，标记 `input_only_applied`/`step_outcome_recorded=false`/`input_may_be_unstepped_or_stepped=true`，永不 Complete；严格 Digest 下 opt-in Input-only 必须 `Failed/DigestCoverageGap`。Digest 缺失/混合/partial/mismatch 分别用 `digest_absent`/`digest_coverage_gap`/`digest_records`/`DigestMismatch` 表达；不得把缺失当作已验证。

9. **哪些 P3 需要在 B4B 前处理？**  
   §12.4 全部；优先级最高的是：Coordinator checkpoint 授权/文件等价声明、`replay_journal_file` 覆盖、R2-B0 与 B3B Input-only 默认语义的文档优先级、`decisions_complete`/`needs_external_reconciliation` 断言精确化、`expected_*` 仅作 harness pin、canonical 只做同构建比较、不得宣称掉电安全。

10. **是否具备 B4B 独立实施条件？**  
   **CONDITIONAL PASS**。具备真实 Producer/文件/Scanner/Replay 连接条件与 C3-E3 子进程基础；但 B4B 必须补齐 file-level replay 与跨进程测试，并对 10b/11/12a 精确 checkpoint 做出授权或文件等价声明。条件关闭前不得进入 B4B；任何 P0/P1 立即停止。

---

## 15. 最终结论

**R2-B4A：CONDITIONAL PASS。**

- 真实 Producer、真实文件、R1 Scanner、B1 Codec、B3B Replay 的连接条件成立；`StateDigest.core_sequence` 无语义阻断；ReplayResult 不授予发送/证书；身份钉扎只有可选期望值，没有受信来源。
- 30 类窗口矩阵已设计完整；大部分可用现有 C3-E3/Worker hook/test-only IO 执行；窗口 10b/11/12a 需要最小 test-only Coordinator checkpoint 或明确文件等价标注。
- B4B 可以独立实施，但必须满足 §13.1 的门禁；B4C 再做独立复核、重复执行、三配置与资源收敛。
- 不得把内部一致性、文件可解析性或 CRC32 误称为外部交易真实性；不得把进程崩溃测试夸大为掉电恢复证明；不得生成 RecoveryCertificate、JournaledDispatchGate 或真实 CTP 发送。

**本轮按授权暂停。不自动进入 R2-B4B/B4C/R3/R4/R5；不 commit、不 push、不 reset、不 clean。**
