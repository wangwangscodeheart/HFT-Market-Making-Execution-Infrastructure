# M1D-R2B4C 跨进程崩溃恢复最终独立验收

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R2B4C-INDEPENDENT-RECOVERY-ACCEPTANCE`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：只读独立审查 + 复核执行 + 覆盖审计。**未修改生产源码、测试、CMake；未 commit/push/reset/clean；未进入 R3/R4/R5。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- B4B 授权范围内的 20 个真实跨进程 E2E 在当前源码上复跑 **20/20 PASS**；Debug/Release/MSVC ASan 全量各 **720/720 PASS**（源码哈希与 B4B 报告一致，按授权复用完整证据）。
- 未发现 P0；未发现 B4B 授权范围内的 P1。
- 不能宣布 B4A 30 窗口“30/30 已直接覆盖”。本报告将窗口分为 **Direct / Equivalent / Mutation / Uncovered**；Uncovered 项已逐项列出，其中部分由既有 C1/C2/C3/B3B 测试支持，但不计为 B4B 新证据。
- 建议：B4B 可作**条件性封板**，封板范围限定为“20-case 跨进程 E2E + 内部前缀恢复证据”；不得据此宣称外部交易恢复、掉电安全或 R3 授权。

---

## 1. 实际 Git 状态与被审查源码

### 1.1 Git

| 项 | 实测 |
|---|---|
| root | `D:/HFT Market Making & Execution Infrastructure` |
| branch | `main` |
| HEAD | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| origin/main | `104fb5e6c00234ef8901235a72896035804a2c77` |
| tag | `project03-m1d-r2b3b-sealed` |
| tag 解析 commit | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| cached diff | 空 |
| tracked 修改 | `CMakeLists.txt`、`journal_coordinator.hpp`、`journal_coordinator.cpp` |
| 新增未跟踪 | B4A 契约、B4B 报告、B4B 四个测试文件、`.idea/`、`test_header_compile.cpp` |

本轮未新增/修改生产源码、测试或 CMake。本报告为唯一新增交付文件。

### 1.2 被审查源码 SHA256

当前值与此前 B4B 报告一致；B4C 复算确认未发生 B4B 收尾后的源码漂移。

```text
91739BBEC5C6F1F4A67723E161AB5CCFBFDBB2AB9A67A810D155972C0C50F5B5  project03/CMakeLists.txt
D5FC31623E6F24979C84DE125A3EAB532FD75700686244EB5ED335572AC067D4  project03/include/p03/journal_coordinator.hpp
EAD8859AE1D37B8099D95CC64A08E572698002602F9B07164F1FFA4BE47502E7  project03/src/journal_coordinator.cpp
B72725E0108C3A9648A57796A0506F5F8B76C31127B049F92B9F94EBAA321E0A  project03/tests/r2b4b_common.hpp
3449CAD4C27226F2817D4D750D9298C773E7AC66C9C786C7725339D8AF37CCC3  project03/tests/r2b4b_producer.cpp
B2D7D0CC119F4F46000607BF01B67724A7ACB65A09A1F9A410BF6AC15EBFC225  project03/tests/r2b4b_recovery.cpp
777ED3A905F6702340C5CFD033EA3A1FFC020DE14A47EDCAB48A805F28BFF48E  project03/tests/r2b4b_recovery_tests.cpp
B13BF9EF7D0515DC2BAF355612DD80EA0BA8E0C5CBD51F9CCF55CF320135F45B  project03/src/core_replay.cpp（B3B 封板字节）
18F73CF0C1F4BE57557A0A212C4B5A0F41722FA7946A201D7AF7062FFE13CBA7  project03/src/journal_scan.cpp
EDDDDA4590974C5B97643E5BF22016A7BFDA199AA66546FBB888F0DBA009E771  project03/src/journal_worker.cpp
613FA547668F490A9EF52F5EF0013E22FE4CDF8D36E5A380D7827B8CC8F2F4C3  project03/src/business_journal_codec.cpp
```

---

## 2. 第一门禁：真实跨进程隔离

### 2.1 Producer

`tests/r2b4b_producer.cpp`：

- `JournalCoordinator coordinator(...)`（line 373）。
- `coordinator.initialize(journal_path)`（374）。
- `coordinator.submit(...)`（388）。
- `coordinator.shutdown()`（403）。
- 生产链路由 `JournalCoordinator` 驱动真实 `JournalWorker` / `JournalWriter` / `JournalFile` / B1 Codec；未用测试代码直接构造完整 Journal 冒充生产文件。
- 部分写入场景使用真实 Win32 IO 的测试 seam（`PartialWriteIo`），仍由真实 Writer 写出真实前缀。

### 2.2 Recovery

`tests/r2b4b_recovery.cpp`：

- CLI 只有 `--journal`、`--out`、`--mode`、`--digest`、`--config-pin`、`--identity-*`、`--run-id`、`--scan-max-bytes`（59-60 及参数解析）。
- `journal_scan_file(...)`（95）与 `replay_journal_file(...)`（96）在 Recovery 新进程中独立调用。
- 不接收 sidecar 路径；不调用 `parse_sidecar`；不读取 Producer 内存/共享内存/未落盘队列。
- 输出仅写 `--out`（209），不在 Journal 目录创建文件。

### 2.3 Controller

`tests/r2b4b_recovery_tests.cpp`：

- `run_producer` 启动 Producer 子进程；`run_recovery` 只传 journal/out/Replay options（318-357），**没有 sidecar 参数**。
- sidecar 只由 Controller 解析（302），用于测试期望；RecoveryResult 只来自 Journal。
- Controller 注入的是故障点/终止/错误 expected pin，不是业务事件、Decision 或 canonical。

### 2.4 独立隔离复核

- `p03_r2b4b_recovery.vcxproj` 中 **无 `P03_TESTING`**；链接生产 `p03_persistence.lib`。
- `p03_r2b4b_producer.vcxproj` 有 `P03_TESTING`，链接 `p03_persistence_test.lib`。
- Producer/Recovery 依赖仅为 `p03_core` + 对应 persistence + KERNEL32/CRT；`dumpbin /dependents` 无 `ws2_32`/CTP/SDK 库。
- 结论：Recovery 未复用旧进程状态或 sidecar 业务结果；第一门禁通过。

---

## 3. 第二门禁：Checkpoint 有效性

### 3.1 实现机制

- Checkpoint hook 仅在 `P03_TESTING` 下编译；默认空（`journal_coordinator.hpp:69-96`）。
- Hook 在现有阶段边界调用，不改变 Durable/ACK → Step → Decision 顺序：
  - `marker_durable_acked`（`journal_coordinator.cpp:324`）
  - `input_durable_before_ack`（458）
  - `input_acked_before_step`（487）
  - `step_applied_before_decision`（509）
  - `decision_durable_acked`（555）
  - `digest_durable_acked`（602）
- Producer hook 写 sidecar、写 phase、`flush/close`，随后 `Sleep(INFINITE)`（`r2b4b_producer.cpp:327-370`，`block_for_termination` line 54-55）。
- Controller 以 10ms 轮询 phase、15s deadline；观察 token 后 `TerminateProcess(0xC3E0)`，等待并校验退出码（`r2b4b_recovery_tests.cpp:219`、`253-286`）。
- 不是以任意 sleep 作为唯一同步；phase 未到、子进程提前退出、退出码不符均失败。
- Recovery 只在 `run_producer` 返回、进程已退出后启动。

### 3.2 独立精确 checkpoint 复核

独立 PowerShell probe（`%TEMP%`，不进入源码树）对 `marker`/`input`/`step` 阶段使用真实 Producer，phase 后 `TerminateProcess(0xC3E0)`：

| 场景 | Producer exit | Sidecar 阶段标志 | Recovery |
|---|---|---|---|
| `input_durable_before_ack` | 50144 = 0xC3E0 | durable=1, ack=0, step=0 | Partial prefix 2，input_only_tail=1，未应用 |
| `input_acked_before_step` | 50144 = 0xC3E0 | durable=1, ack=1, step=0 | 同上 |
| `step_before_decision` | 50144 = 0xC3E0 | durable=1, ack=1, step=1 | 同上（文件仍无 Decision） |

三场景 Journal SHA256 完全相同；sidecar 是唯一阶段区分来源。结论：checkpoint 真正停在目标阶段，未被 Worker 继续推进；第二门禁通过。

---

## 4. B4A 30 窗口覆盖矩阵

分类：**A Direct** 实际故障注入；**B Equivalent** 文件事实等价；**C Mutation** 文件副本篡改；**D Uncovered** 未证明。  
“既有测试”不计为 B4B 新证据，只说明风险是否另有覆盖。混合标签表示同一窗口的 Producer 侧/Recovery 侧或不同变体覆盖不同；该窗口仍不能整体计为 Direct。

| # | 窗口 | B4B / 独立证据 | 类别 | 说明 |
|---|---|---|---|---|
| 1 | 文件未创建 / 0 字节 | B4C 独立 probe：missing→ReadFailed/JournalScan；0 字节→InvalidHeader/JournalScan；均无 state | D（Producer create-failure）/ A（Recovery 侧） | Producer 的 `create_new` 失败路径未作为 B4B E2E 执行；Recovery 侧 fail-closed 已实测 |
| 2 | Header 部分/未同步 | 无 B4B；既有 `JOURNAL_FILE_CHILD_*`、`JOURNAL_C2D_D1` | D | 既有 C1/C2 覆盖，不计 B4B |
| 3 | Header Durable，Marker 未开始 | B4C header-only 副本 probe：EmptyJournal/MissingMarker，无 state；Producer 侧未冻结 | D（Producer）/ C（副本） | 恢复侧行为已实测；Producer 进程内 H 事实未注入 |
| 4 | Marker 部分写入 | `R2B4B_marker_partial_write_no_marker_state` | A | TailIncomplete；Failed/MissingMarker；无 state |
| 5 | Marker 完整、Durable 未知 | `R2B4B_marker_durable_crash_equals_marker_only_bytes` + 正常 Marker-only | B | 完整 Marker 字节等价；pre-sync/ACK 旧事实不可恢复；C3-E3 `batch_written_no_sync` 支持写可见性 |
| 6 | Marker Durable+ACK | `R2B4B_marker_durable_crash_equals_marker_only_bytes` | A | 精确 checkpoint |
| 7 | Input Admission 成功、未落盘 | Marker-only 文件等价 + C3-E3 `admission_only/queued_residue` | B | 文件 M-only 与 #6 相同；admission 内存事实不可恢复；无 Input Record |
| 8 | Input 部分写入 | `R2B4B_input_partial_write_tail_incomplete` | A | 真实 IO 部分写；TailIncomplete prefix 2 |
| 9 | Input 完整写入、未 Sync | `R2B4B_input_durable_before_ack` 文件等价 + C3-E3 `batch_written_no_sync` | B | 完整 I 字节等价于 durable 后；sync/ACK/step 不可恢复；严格不应用 Input-only |
| 10 | Input Durable 后、ACK 前 | `R2B4B_input_durable_acked_step_file_equivalence` | A | 精确 checkpoint |
| 11 | Input ACK 后、Step 前 | `R2B4B_input_acked_before_step` | A | 精确 checkpoint |
| 12 | Step 后、Decision 前 | `R2B4B_step_before_decision` | A | 精确 checkpoint；sidecar step=1，文件无 Decision |
| 13 | Decision 部分写入 | 无 B4B；既有 C3-E3 partial record/trailer、B3B tail partial | D | 无 Decision 完整记录；恢复只能用完整前缀；不计 B4B |
| 14 | Decision 完整、Durable 未知 | `R2B4B_decision_durable_then_crash` + 正常 multi 字节等价；C3-E3 `batch_written_no_sync` | B | 完整 D 字节等价；sync/ACK 不可恢复；无 Digest 时 canonical 不由 Digest 证明 |
| 15 | Decision Durable+ACK | `R2B4B_decision_durable_then_crash` | A | 精确 checkpoint |
| 16 | StateDigest 部分写入 | `R2B4B_complete_transactions_with_incomplete_digest_tail` | A | G3 部分写；Partial；digest gap |
| 17 | StateDigest Durable+ACK | `R2B4B_digest_durable_then_crash` | A | 精确 checkpoint |
| 18 | Worker Faulted 与 Stop 竞争 | 无 B4B；既有 C3-E2/E4 fault/stop | D | 不是恢复点；既有 C3 覆盖；不计 B4B |
| 19 | 多事务连续提交后崩溃 | `input_partial`（2 完整 + I3）、`decision_durable`、`digest_durable`、multi 正常 | A | 覆盖多事务完整前缀与尾部 |
| 20 | 文件尾部不完整 | `input_partial`、`digest_partial` | A | TailIncomplete；只用 complete_bytes |
| 21 | 错误 CRC | `R2B4B_corrupt_batch_no_takeover_state` | C | 副本破坏；R1 Corrupt；Failed/JournalScan；无 state |
| 22 | 错误 Journal Identity / WriterEpoch（文件） | 无 B4B 文件 mutation；`wrong_expected_identity` 是 pin mismatch，不是文件 mutation | D | 既有 B3B/scanner identity/epoch 测试；B4B 未改文件 identity |
| 23 | 业务 event_seq gap/duplicate | 无 B4B mutation；既有 B3B `event_seq_gap/duplicate` | D | Replay fail-closed 既有证据；不计 B4B |
| 24 | Decision 与 Input Boundary 冲突 | 无 B4B mutation；既有 B3B decision boundary 测试 | D | 既有 Replay 证据；B4B 只测完整 Decision 匹配 |
| 25 | StateDigest 不匹配 | `R2B4B_digest_mismatch_mutation`、`R2B4B_digest_core_sequence_zero_semantics` | C | 副本篡改 CRC/core_sequence；Failed/DigestMismatch |
| 26 | Config/Anchor 不匹配 | `wrong_expected_config`、`wrong_expected_identity`、`wrong_expected_run_id`（A）；Marker day/anchor 文件 mutation 未做（D） | A/D | pin 不一致已实测 fail-closed；文件内 anchor/day 篡改未做 |
| 27 | Marker-only | `R2B4B_marker_only` | A | MarkerOnly；初始 canonical；SHA 不变 |
| 28 | 尾部 Input-only | `input_durable/acked/step` 严格 + opt-in；`input_only_strict_opt_in_and_required_digest` | A | 默认不应用；opt-in 只应用尾部；strict Digest Failed |
| 29 | 多完整事务后损坏尾部 | 29a：`input_partial`/`digest_partial`（A）；29b：`corrupt_batch_no_takeover_state`（C） | A/C | TailIncomplete 用前缀；Corrupt 直接 Failed |
| 30 | 重放中途失败 | `digest_mismatch_mutation` 在事件 2 Digest 处失败（C）；Decision 字段/关联变体未做（D） | C/D | 既有 B3B Decision mismatch 证据；B4B 未改 Decision 字段 |

### 4.1 Equivalent 证据要求逐项说明

| 等价组 | 实际测试 | 文件/前缀等价依据 | Replay 输入是否一致 | 不可恢复旧进程事实 | 为什么不会掩盖新业务风险 |
|---|---|---|---|---|---|
| #5 Marker 完整未 sync ↔ #6 Marker durable | `marker_durable_crash_equals_marker_only_bytes` | 都是完整 Marker batch，字节相同；正常 Marker-only 同字节 | 是（同一完整前缀） | 是否 sync/ACK | 无业务事件；MarkerOnly 只暴露初始状态 |
| #7 Admission 未落盘 ↔ Marker-only | `marker_only`/`marker_durable` + C3-E3 admission | 文件仅 M；无 Input Record | 是（MarkerOnly） | admission 是否发生、队列内容 | 无业务事实可重放；不产生业务状态 |
| #9 Input 完整未 sync ↔ Input durable 前 ACK | `input_durable_acked_step_file_equivalence` | 完整 Input batch 字节相同；三窗口 SHA 相同 | 是（Strict 只看 Decision 前缀） | sync、ACK、step | 默认严格不应用 Input-only；状态停在最后一个 Decision |
| #14 Decision 完整未 sync ↔ Decision durable | `decision_durable_then_crash` + 正常 multi | 完整 Decision batch 字节相同（独立 probe SHA 相同） | 是（完整 Decision 前缀） | sync、ACK | Decision 全字段校验；无 Digest 时不声称 canonical 已验证 |

### 4.2 Uncovered 项判断

| # | 独立安全语义 | 既有测试 | 是否阻断 B4B 封板 | 剩余风险 / 适用范围 |
|---|---|---|---|---|
| 1 Producer create-failure | 创建失败必须 fail-closed | JournalFile/C2D | 否（B4B 是测试设施） | 文件不存在/0 字节恢复侧已实测；Producer create-failure 未做 |
| 2 Header 部分/未同步 | Header 可见 ≠ durable | C1/C2 | 否 | 既有 C1/C2；B4B 未复现 |
| 3 Producer H、M 未开始 | 无 Marker 不可重放 | C1/C2 | 否 | 恢复侧 header-only 已实测；进程内 H 未注入 |
| 13 Decision 部分写 | 只信完整前缀 | C3-E3/B3B | 否 | 无完整 Decision；B4B 未做 Decision 部分写 |
| 18 Fault/Stop 竞争 | Faulted/Stopped 不是恢复点 | C3-E2/E4 | 否 | 并发生命周期风险留给 C3/TSan |
| 22 文件 identity/epoch mutation | 错身份不得可信恢复 | B3B/scanner | 条件性 | B4B 只验证 pin mismatch；文件 mutation 未做 |
| 23 event_seq gap/dup | 业务顺序无效必须 Failed | B3B | 条件性 | B4B 未做 payload mutation |
| 24 Decision boundary 冲突 | 关联错误必须 Failed | B3B | 条件性 | B4B 未做 Decision 字段 mutation |
| 26 Marker day/anchor mutation | 历史 config/anchor 必须自洽 | B3B/C1 | 条件性 | expected_config pin 已测；文件内 day/anchor 未做 |
| 30 Decision 字段中途失败 | 中途失败不得暴露 prefix 状态 | B3B | 条件性 | B4B 只做 Digest 中途失败 |

这些 D 项不构成本轮 P0/P1，因为 B4B 没有真实发送授权；但它们阻止“30/30 全部已由 B4B 直接验证”的表述。

---

## 5. 第四门禁：`replay_journal_file` 与 `journal_scan_file`

### 5.1 相同规则

| 检查 | 两者行为 |
|---|---|
| 只读打开 | `GENERIC_READ`，`OPEN_EXISTING` |
| 共享模式 | `share mode 0` |
| 文件大小上限 | 读前检查 `max_file_bytes` |
| 64 位长度 | `GetFileSizeEx` / `uint64_t` |
| 短读 | 继续读；读到 0 为 `ZeroProgress` |
| 读后稳定性 | 重查 size + `LastWriteTime`；不一致为 `UnstableInput` |
| 扫描核心 | `journal_scan_bytes` |
| 写/修复/截断 | 无 |

### 5.2 差异

| 项 | `journal_scan_file` | `replay_journal_file` |
|---|---|---|
| 文件包装 | `Win32ScanSource` + `journal_scan_source` | 自己的 `read_journal_file` |
| 错误分类 | 直接返回 `ReadFailed/ZeroProgress/UnstableInput` | 非 `AllocationFailure/FileTooLarge` 折叠为 `ReplayFailure::JournalScan`；具体状态保留在 `tail.scan_status` |
| 扫描/解码 | 扫描返回 | 同一 buffer 先 `journal_scan_bytes`，再按 `complete_bytes` 解码 |
| 失败 state | 无状态 | `fail()/resource_failure()` 清空 `state_view` |

### 5.3 关键问题回答

1. **相同规则**：只读、share 0、大小上限、64 位长度、短读/零进度、读后 size/write-time 稳定检查、同一扫描核心、不写/不修复。
2. **折叠错误**：`ReadFailed`、`ZeroProgress`、`UnstableInput` 在 `ReplayFailure` 层都变成 `JournalScan`；`AllocationFailure`/`FileTooLarge` 变 `ResourceFailure`。具体 scan 状态仍需看 `tail.scan_status`。
3. **不稳定输入误判 Clean/Complete？** `replay_journal_file` 读后稳定检查失败会清空 bytes 并返回 `UnstableInput`，不会进入 scan/decode；未发现该放行路径。
4. **谁保证独占/静止？** 单次 `replay_journal_file` 靠 share 0 + 读后稳定性检查；跨 `journal_scan_file` 与 `replay_journal_file` 两次调用之间没有跨调用锁，需要调用方保证文件静止。
5. **B4B 新进程测试是否满足？** 是：Controller 在 Producer 退出后才启动 Recovery，Producer 不再持有句柄；Journal 目录独立，测试期间无其他写入者。该前置条件由测试调度保证，不代表生产环境自动具备。
6. **风险等级**：单次 Replay 内无 P0/P1；跨 scan/replay 双读与错误折叠为 P2/P3 接口限制。

独立文件级 probe：

| 输入 | R1 scan | Replay | state |
|---|---|---|---|
| 不存在文件 | `ReadFailed` | `Failed/JournalScan` | 无 |
| 0 字节 | `InvalidHeader` | `Failed/JournalScan` | 无 |
| 仅 Header（192B，真实文件头副本） | `Empty` | `EmptyJournal/MissingMarker` | 无 |

均未创建、修复或截断文件。

---

## 6. 第五门禁：业务重放一致性

源码核查：

- **Marker 初始锚点**：`process_marker` 解码 Marker，校验 config CRC、initial_event_seq、run_id、day==anchor.day、expected_config，构造隔离 `CoreLoop`，校验 initial canonical CRC（`core_replay.cpp:265-361`）。
- **Config/Anchor 历史值**：Replay 使用 Marker 内历史 config；无 expected_config 时不使用当前默认配置。
- **Journal Sequence 与 event_seq 分离**：R1 校验 batch/record sequence；Replay 校验业务 event_seq；独立测试 `R2B4B_event_sequence_vs_journal_record_sequence` 得到 scan verified_sequence=10、业务 last_event_seq=3。
- **Decision 关联**：`process_decision` 检查 event_seq、input_batch、input_last_sequence，再独立 `core_->step` 并逐字段比较 `StepResult`（`core_replay.cpp:423-486`）。
- **StateDigest**：`last_core_sequence_` 来自该 `StepResult.core_sequence`；Digest 比较 core_sequence、canonical size/CRC、config_digest、trading_day、anchor_epoch（`core_replay.cpp:488-568`）。
- **Input-only**：默认 `EvidenceStrict` 不应用；opt-in 只应用尾部一次，状态 Partial，`step_outcome_recorded=false`，`input_only_applied=true`（`core_replay.cpp:752-816`）。
- **RequireForEveryEvent**：缺口在推进前或 finalize 时 `Failed/DigestCoverageGap`，`state_view` 清空。
- **Failed 不可接管**：`fail()`/`resource_failure()` 均 `state_view.reset()`、`diagnostic_only=true`。
- **Complete 边界**：Complete 只表示内部已验证前缀；无 Digest 时 `digest_absent=true`，不证明 canonical 摘要；不证明外部状态。

独立复核：

- Input-only opt-in：Partial，applied_steps=3，decision_verified=2，input_only_applied=1，step_outcome_recorded=0，state present。
- 同一文件 RequireForEveryEvent：Failed/DigestCoverageGap（failure 18），state absent，diagnostic_only=1。
- 错 expected_identity/config/run_id：failure 20/19/20，state absent，diagnostic_only=1，诊断字段分别为 `journal.identity`、`marker.config`、`marker.run_id`。
- 多事务 + Digest：Complete，decision_verified=3，digest_verified=3，canonical 与独立 expected CoreLoop 一致。

未使用 sidecar 让 Replay 变绿；sidecar 只在 Controller 比较。

---

## 7. 第六门禁：ACK 不可逆推

独立三窗口 probe（真实 Producer，`TerminateProcess(0xC3E0)`）：

| 窗口 | SHA256 | Sidecar | Recovery |
|---|---|---|---|
| Input Durable、ACK 前 | `0117D47A…A066F4B` | durable=1, ack=0, step=0 | Partial prefix 2；input_only_tail=1；input_only_applied=0 |
| Input ACK、Step 前 | 同一 SHA | durable=1, ack=1, step=0 | 完全相同 |
| Step 后、Decision 前 | 同一 SHA | durable=1, ack=1, step=1 | 完全相同 |

结论：

- Owner ACK 是旧进程内事实；相同 Journal 字节不能区分 ACK 前/后、Step 前/后。
- ReplayResult 没有 ACK 字段；`durable_ack_not_reconstructible=true`；不虚构 ACK。
- 完整可解析 Record 不等于已收到 ACK；`FlushFileBuffers` 成功不等于掉电安全。
- Decision/Digest 独立 probe 同样显示：`decision_durable` 与正常 `multi` SHA 相同（`BCDDF72A…CE0BB`）；`digest_durable` 与正常 `multi_digest` SHA 相同（`2DD5E56C…5CB044`）。

---

## 8. 第七门禁：Test-only Hook 生产隔离

| 目标 | `P03_TESTING` | 结论 |
|---|---|---|
| `p03_persistence` | 无 | 生产库无 hook |
| `p03_r2b4b_recovery` | 无 | Recovery 无测试控制入口 |
| `p03_persistence_test` | 有（PRIVATE） | 测试库 |
| `p03_tests` | 有（PRIVATE） | 测试 Controller |
| `p03_r2b4b_producer` | 有（PRIVATE） | 测试 Producer |

- Hook 类型、成员、调用点全部 `#ifdef P03_TESTING`；默认空。
- 生产构建的 `CoordinatorConfig` 不包含 hook 字段；不暴露外部 checkpoint 控制。
- Hook 不改变 Durable/ACK/Step/Decision 写序；不触发发送；不绕过 Journal 校验。
- Hook 在 Coordinator mutex 内调用；Producer hook 不调用 `snapshot()`；sidecar 使用独立 mutex；未发现锁环。
- Debug/Release/ASan 的测试目标均使用同一 `P03_TESTING` 隔离；生产目标三配置均无宏。未发现配置差异导致测试/生产行为不一致。

---

## 9. Debug / Release / MSVC ASan 证据

源码 SHA256 与 B4B 报告一致，按任务授权复用 B4B 完整全量证据，并复跑 B4B 专项：

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug 全量 | 720/720 PASS，exit 0；聚合 718/0/98,778 | `evidence-local/r2b4b/20261212_debug/` |
| Release 全量 | 720/720 PASS，exit 0；聚合 718/0/98,794 | `evidence-local/r2b4b/20261212_release/` |
| MSVC ASan 全量 | 720/720 PASS，exit 0；聚合 718/0/98,788；stderr 0；无 ASan marker | `evidence-local/r2b4b/20261212_asan/` |
| B4B E2E 复跑 | 20/20 PASS，exit 0 | `%TEMP%/p03_b4c_b4b_ctest.log` |
| 语义专项复跑 | 6/6 PASS（wrong pins、digest mutation、event/record seq、input-only） | `%TEMP%/p03_b4c_targeted.log` |

- `/W4 /WX`：Debug/Release/ASan 均 `warning C`=0、`error C`=0、`error LNK`=0。
- ASan 配置：`-DCMAKE_CXX_FLAGS="/fsanitize=address /Zi"`、`-DCMAKE_EXE_LINKER_FLAGS="/INCREMENTAL:NO"`、`ASAN_OPTIONS=abort_on_error=1`；`p03_tests.exe` 依赖 `clang_rt.asan_dynamic-x86_64.dll`。
- 三配置 CTest 均包含 20 个 R2B4B 用例。

---

## 10. ASan、TSan 与强制终止限制

- MSVC ASan 对正常退出进程的代码路径提供内存错误检测；Controller/Recovery 正常退出均受覆盖。
- `TerminateProcess` 强制终止的 Producer 不执行正常 ASan 退出期检查；crash Producer 的退出期报告不可用。ASan 不能证明所有内存安全缺陷。
- TSan 未执行：MSVC 不提供 TSan；环境无 clang++/g++/clang-cl/WSL 发行版。没有 TSan 不等于并发实现不安全，但并发竞态未被工具证明。
- 可用的并发证据是 C3-E2/E4 的确定性交错/故障测试与 B4B checkpoint Gate；它们不是 TSan 等价物。
- 未做真实掉电/torn write/内核崩溃；进程终止测试不是掉电持久性测试。

---

## 11. P0/P1/P2/P3

### P0

无。当前无真实发送路径、无 RecoveryCertificate、无 DispatchGate；错身份不会获得真实恢复授权。

### P1

未发现。逐项：

- 未验证 Input 进入 Step：默认严格不应用 Input-only；Coordinator 顺序未变。
- Decision/Digest 冲突被忽略：Fail/Partial 语义与测试一致。
- 跨进程恢复错误状态却 Complete：完整事务 canonical 与独立 expected/sidecar 一致；无 Digest 的 Complete 不声称 canonical 已验证。
- Failed 暴露可接管 state：`state_view` 清空、`diagnostic_only=true`。
- 文件变化误判成功：单次 Replay 有 share 0 + 稳定性检查；B4B 前置条件由 Controller 保证。
- Hook 允许生产绕过 Durable/ACK：生产/Recovery 无 `P03_TESTING`，hook 默认空。

### P2

1. 受信身份来源未接入；expected pins 是 harness 常量，CRC32 非密码学认证。
2. 进程崩溃 ≠ 物理掉电；无 torn write/文件系统崩溃验证。
3. TSan、长期 Soak、恢复 SLA 缺失。
4. `canonical_state()` 实现定义；只做同构建比较。
5. 当前仅 synthetic fixture，不是真实账户/CTP 配置。
6. 强制终止 Producer 不经过 ASan 退出检查。
7. 跨 `journal_scan_file`/`replay_journal_file` 两次读没有跨调用文件锁；生产恢复需保证文件静止。
8. `Complete` 无 Digest 时只证明 Decision 级前缀，不证明 canonical 摘要。

### P3

1. `replay_journal_file` 使用独立 `read_journal_file`，未直接复用 `journal_scan_file` 包装；错误分类折叠需看 `tail.scan_status`。
2. Recovery 的补充 R1 scan 与 Replay 是两次独立读，存在非原子证据窗口。
3. Hook 虽 test-only，但修改了生产头/源文件；依赖 `PRIVATE` 宏隔离。
4. Uncovered 窗口（第 4 节 D 项）。
5. 零发送仅结构性证明，无运行时发送计数器。
6. `decisions_complete` 在 MarkerOnly 是真空真值；`needs_external_reconciliation` 分支相关，需按状态解读。

---

## 12. 是否建议 B4B 正式封板

**建议条件性封板，不建议无条件封板。**

- 可以封板：B4B 20-case 跨进程 E2E、Debug/Release/ASan 全量、Hook 隔离、文件只读、ACK 不可逆推证据均已成立。
- 不可以声称：B4A 30 窗口 30/30 直接覆盖；真实掉电安全；外部交易恢复；受信身份；R3 授权。
- 封板范围建议明确为：“R2-B4B 跨进程 E2E 测试设施与内部前缀恢复证据（20-case scope）”，并附本报告 §4 的 D 项和 §11 的 P2/P3 作为正式接受限制。

---

## 13. 是否可以宣布 R2 内部崩溃恢复链路完成

**只能条件性宣布。**

- 对 L1–L4 的内部前缀：在已覆盖的完整事务、Input-only、Digest、TailIncomplete、错误 pin、Mutation 场景中，Recovery 能从真实 Journal 独立重建，且不依赖 sidecar/旧进程状态；可以宣布“B4B 授权范围内的内部崩溃恢复链路完成”。
- 不能宣布：完整 30 窗口、外部交易状态、掉电安全、受信身份、RecoveryCertificate/Gate/CTP。上述属于 R3/R4/R5 或后续授权。

---

## 14. R3 的严格前置条件

R3 开始前必须先满足/明确：

1. **受信身份来源**：account/journal/run/WriterEpoch/RecoveryEpoch/LossGeneration 不得只依赖 harness pin 或 CRC32；必须有受信来源或更强认证。
2. **独占、静止 Journal 快照**：生产恢复必须保证 scan/replay 针对同一静止字节快照，或使用单次读取 + 同 buffer 的原子证据；不能依赖两次独立读。
3. **外部对账**：真实委托、成交、持仓、资金、订单终态必须由 R3 对账；Replay Complete 不等于外部一致。
4. **证书/门禁**：RecoveryCertificate、JournaledDispatchGate 只能另行授权实现；ReplayResult 不得直接作为发送许可。
5. **Digest/覆盖策略**：明确 `RequireForEveryEvent`、无 Digest Complete 的业务含义；不得把无 Digest Complete 当作 canonical 已验证。
6. **掉电/并发验证**：需要掉电/torn write、TSan/等价并发验证、Soak/SLA 的真实证据；当前均未完成。
7. **Uncovered 窗口**：R3 前应覆盖或书面接受 §4 D 项，尤其是文件 identity/epoch mutation、event_seq/boundary mutation、Decision 中途失败、Fault/Stop 竞争。
8. **禁止旧意图重发**：R3 仍不得自动重发旧交易意图；任何发送路径必须独立授权并受 DispatchGate 约束。

---

## 15. 最终判定

**CONDITIONAL PASS。**

B4B 的 20-case 跨进程恢复设施、真实 Producer/Recovery 隔离、关键 checkpoint、文件只读、ACK 不可逆推、Test-only hook 隔离与三配置全量验证均成立；未发现 P0/P1。条件来自 B4A 30 窗口的 D 项、无 TSan/掉电验证、跨调用文件快照非原子、受信身份未接入，以及强制终止 Producer 的 ASan 退出限制。完成本轮后暂停，不进入 R3/R4/R5；未 commit/push/reset/clean。
