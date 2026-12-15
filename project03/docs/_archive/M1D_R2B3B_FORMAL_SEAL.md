# M1D-R2B3B 正式封板记录（Replay Engine）

日期：2026-12-07
任务编号：`M1D-R2B3B-FORMAL-SEAL`
仓库：`D:\HFT Market Making & Execution Infrastructure`
范围：R2-B3B 正式封板基线核验、证据边界记录、Git commit/tag。**本轮不开发 Replay Engine，不实现 R2-B4/R3/R4/R5。**

## 1. 结论

**封板核验：PASS；已完成正式封板（commit + annotated tag）。**

- 未发现新增 P0/P1。
- P2-1（严格 DigestPolicy 下 opt-in Input-only 错误返回 Partial）已在源码修复：`RequireForEveryEvent` 且 `input_only_applied` 时返回 `Failed / DigestCoverageGap`，并丢弃 `state_view`（`src/core_replay.cpp:802-815`）。
- P2-2（CRC32 非密码学认证）作为受控限制正式接受（见 §7）。
- 历史独立验收（`M1D_R2B3B_FINAL_ACCEPTANCE.md`）为修复前 CONDITIONAL PASS；其封板前置条件“把审查过的确切字节集 commit/tag”由本轮完成。修复后权威字节以 `M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md` 为准。

## 2. Git 基线与封板指针

| 项 | 值 |
|---|---|
| 分支 | `main` |
| 封板前 HEAD | `104fb5e6c00234ef8901235a72896035804a2c77` |
| 封板前 origin/main | `104fb5e6c00234ef8901235a72896035804a2c77`（与 HEAD 相同） |
| 封板前 tag | 无同名 tag |
| 封板 commit | 本提交（父提交为 `104fb5e…`） |
| Tag | `project03-m1d-r2b3b-sealed`（annotated，无 force，不覆盖） |

由于 Git commit hash 无法在提交内容中自引用，本记录以 annotated tag 作为封板 commit 的唯一权威指针。确切断言：

```text
git rev-parse project03-m1d-r2b3b-sealed^{commit}
```

该命令输出即封板 commit 的 SHA，且该 commit 的树包含本文件与 §3 全部文件。

## 3. 精确封板文件清单（19 个）

**构建接线（1）**
- `project03/CMakeLists.txt`（tracked，modified：将 `journal_coordinator.cpp`、`core_replay.cpp` 接入 `p03_persistence` / `p03_persistence_test`，并注册 `journal_coordinator_tests.cpp`、`core_replay_tests.cpp`）

**生产实现（4）**
- `project03/include/p03/journal_coordinator.hpp`（新增，R2-B2A 依赖）
- `project03/src/journal_coordinator.cpp`（新增，R2-B2A 依赖）
- `project03/include/p03/core_replay.hpp`（新增）
- `project03/src/core_replay.cpp`（新增）

**测试（3）**
- `project03/tests/journal_coordinator_tests.cpp`（新增，R2-B2A 依赖）
- `project03/tests/core_replay_tests.cpp`（新增）
- `project03/tests/journal_worker_tests.cpp`（tracked，modified：C3 fault token 竞态测试修复）

**契约澄清文档（1）**
- `project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`（tracked，modified：§6 增加 1 行线性化点说明）

**契约与验收记录（10）**
- `project03/docs/M1D_R2B2A_JOURNAL_COORDINATOR_REPORT.md`
- `project03/docs/M1D_R2B2A_FINAL_ACCEPTANCE.md`
- `project03/docs/M1D_R2B2A_P2_RESULT_FIX_REPORT.md`
- `project03/docs/M1D_R2B2A_C3_FAULT_TOKEN_RACE_REVIEW.md`
- `project03/docs/M1D_R2B2A_C3_FAULT_TOKEN_TEST_FIX_REPORT.md`
- `project03/docs/M1D_R2B3A_REPLAY_CONTRACT.md`
- `project03/docs/M1D_R2B3B_REPLAY_ENGINE_REPORT.md`
- `project03/docs/M1D_R2B3B_FINAL_ACCEPTANCE.md`
- `project03/docs/M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md`
- `project03/docs/M1D_R2B3B_FORMAL_SEAL.md`（本文件）

### 依赖关系说明

- R2-B1（Business Journal Codec）已在 `104fb5e` 提交，本轮未改。
- R1 Scanner、C1/C2/C3、CoreLoop 均已在 `104fb5e` 提交，本轮无 tracked 源码修改（`git diff -- project03/src project03/include` 仅新增未跟踪文件，无既有生产源码改动）。
- R2-B2A（JournalCoordinator）此前未提交；`core_replay_tests.cpp` 直接包含 `p03/journal_coordinator.hpp`，且 CMake 链接 `journal_coordinator.cpp`。为保证封板里程碑**可独立构建**，本轮将 R2-B2A 生产实现、测试与其 P2 修复一并提交为依赖。
- `M1D_R2B2A_FINAL_ACCEPTANCE.md` 为修复前独立验收，其记录的 Coordinator SHA256（`546C1F40…`／`B74352BE…`／`4DCB4548…`）对应修复前字节；修复后权威字节见 `M1D_R2B2A_P2_RESULT_FIX_REPORT.md`，与本次封板字节一致（见 §4）。二者构成正常“验收 → 修复 → 复验”审计链，不存在未解释的字节矛盾。

## 4. 核心源码 SHA256（工作区实测，与验收报告一致）

```text
68BFE62952429382C5248156B50AA3E2C8B777F22F27000A4FD5D6E48F4BFD54  project03\include\p03\core_replay.hpp
B13BF9EF7D0515DC2BAF355612DD80EA0BA8E0C5CBD51F9CCF55CF320135F45B  project03\src\core_replay.cpp
A693747D66F68619EC59B5DE73BCF05F62F12FEEC8323F85EFBB55159FC5C631  project03\tests\core_replay_tests.cpp
3A16FF5D3293AE9C3AD490AE962EB63A901BEBCB55B87579C878484083DA9713  project03\CMakeLists.txt
DDBD6D6AD24C96D1F4F6DAB6BF511D3D86D954E882034607CC96EBA445C373B1  project03\include\p03\journal_coordinator.hpp
3FCD9224460E49EBB7E1AF2503CA8A1DAA581A9CEC5B9193E02611B1E9C56EF6  project03\src\journal_coordinator.cpp
5272852495118EA90E67DAF8493050F1DC8DB747DBB50C4547EB4A69F838C038  project03\tests\journal_coordinator_tests.cpp
C0C60401ABCCA5E486F4FC2254420352583951D34977810A622D9728C1D8DB91  project03\tests\journal_worker_tests.cpp
BA54078E5BF800D1E583A495C30AED856C5A506B47B913963AA628821FBD2154  project03\docs\M1D_PHASE_C_C3D_CONTRACT.md
```

上游未改源码（与验收报告一致）：`src/journal_scan.cpp 18F73CF0…`、`src/journal_format.cpp 8C766FFE…`、`src/business_journal_codec.cpp 613FA547…`、`src/core.cpp 500E6D40…`、`src/journal_worker.cpp EDDDDA45…`。

文档 SHA256（便于比对）：

```text
11384EBF5134ADB95FB7A95474ED0D8685802BF1F729E40B99FC641780DDFD46  project03\docs\M1D_R2B3A_REPLAY_CONTRACT.md
A46E7E959ADA5D84268EE631C8D83F2E7AC62BDAEFE9B92D57CFF9BF868CCA45  project03\docs\M1D_R2B3B_REPLAY_ENGINE_REPORT.md
9ED6C22E9C2E84744ED7C643F041115417B9E77A3A620216D0F6686448990F44  project03\docs\M1D_R2B3B_FINAL_ACCEPTANCE.md
9BEBA763A777E005ED5BC5C67FECB54FCF5F9117B8AC1A48A8B4A6E7A092F930  project03\docs\M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md
E61074775437A815DDA8695803FD529C1143268605A90FE61ED2A977C3A34AEC  project03\docs\M1D_R2B2A_JOURNAL_COORDINATOR_REPORT.md
E3A4069281A387510DD07F3E95EE5AA874AE58726824425E8B6A13AF463D7F96  project03\docs\M1D_R2B2A_FINAL_ACCEPTANCE.md
D7D2AE059F98FED576AE11700219D1D97FFF5789B371CF0652CC9EC8F5D0F16A  project03\docs\M1D_R2B2A_P2_RESULT_FIX_REPORT.md
510F7E330B1204EAA2AFE9E91E34D164F0A133436ED503621FA703A14A05126F  project03\docs\M1D_R2B2A_C3_FAULT_TOKEN_RACE_REVIEW.md
7C9E5CDDEA3BDC73C56EA141FCF2A8C9C1712768B8597AC78EA951381D3F3079  project03\docs\M1D_R2B2A_C3_FAULT_TOKEN_TEST_FIX_REPORT.md
```

本文件自身 SHA256 由封板 commit 树固定（避免自引用不回填）。

## 5. 验收结果（复用最终证据）

源码 SHA256 与 `M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md` 完全一致，构建配置未变，故直接复用该轮证据，不重复消耗算力：

| 配置 | 全量 CTest | Replay | 聚焦 | 结果 |
|---|---|---|---|---|
| Debug（VS17 x64，`/W4 /WX`） | 700/700 PASS | 48/48 | 245/245 | PASS |
| Release（fresh `%TEMP%`） | 700/700 PASS | 48/48 | 245/245 | PASS |
| MSVC ASan（RelWithDebInfo） | 700/700 PASS，无 ASan 报告 | 48/48 | 245/245 | PASS |

- 全量 700 = 修复前 695 + 新增 5；Replay 48 = 修复前 43 + 新增 5。
- R2-B2A P2 结果语义修复：三种配置各 652/652 PASS，Coordinator 40/40 PASS。
- 测试计数实测：`core_replay_tests.cpp` 48 个 `TEST_CASE`，`journal_coordinator_tests.cpp` 40 个；无 `DISABLED`/`#if 0`/跳过标记。
- 无 P0/P1；P2-1 已修复，P2-2 已书面接受。

## 6. 恢复证明边界

**已证明：**
- 使用受控 Journal 输入。
- 验证 RecoveryMarker 与历史配置（config CRC、initial canonical CRC、trading day/anchor）。
- 按 Journal 原始 Batch/Record 顺序执行内部确定性重放。
- 逐字段校验 TxDecision（`StepResult` 全字段）。
- 按指定 `DigestPolicy` 校验 StateDigest（`through_event_seq`、`core_sequence`、`canonical_size`、`canonical_crc32`、`config_digest`、`trading_day`、`anchor_epoch`）。
- 对不完整（TailIncomplete）、冲突（DecisionMismatch/DecisionAssociation）、覆盖缺口（DigestCoverageGap）进行失败或受限分类。
- 结构上不提供外部发送资格：无 Send/CTP/socket/Dispatch API，`certificate_generated`/`dispatch_gate_touched`/`external_effects` 恒为 false。

**尚未证明：**
- Journal 来源具备密码学真实性。
- 外部交易所委托、成交、持仓、资金已一致。
- 已获得 RecoveryCertificate。
- 真实 DispatchGate 已安全开放。
- 真实 CTP 崩溃恢复已完成。

## 7. P2-2 正式限制（受控接受）

CRC32 仅提供完整性/一致性校验，**不提供密码学真实性**。Marker config、initial canonical state、StateDigest、Journal header/batch 均以 CRC32 校验，可被能同时重写字节的对手伪造。

正式要求：
- R3 及其后的恢复决策**必须**依据受信来源的 `expected_identity`、`expected_config`、`expected_run_id` 或经批准的更强认证机制核对身份。
- 不得将未钉扎的 CRC32 一致性解释为外部真实性证明。
- 即使身份字段匹配，也不得宣称 CRC32 具备恶意篡改认证能力。

## 8. 剩余 P3（非阻断，进入 R3 前复核）

B3B：
1. `coverage.decisions_complete` 在 Marker-only / 无 pending 的 TailIncomplete 下可能为真空真值；R3 前需明确“已验证前缀内所有已发现 Input 均有 Decision”的语义，或置 false。
2. `needs_external_reconciliation` 并非在所有分支恒为 true（`Failed`/`EmptyJournal` 下为 false）；报告表述需精确化。
3. Marker `config_digest` 是由 config 字节尾部 CRC 派生，非独立持久化字段；`expected_config` 仍可外部钉住，StateDigest 的 `config_digest` 为独立字段并逐项比较。
4. 契约文档小幅不一致：`last_applied_event_seq` 与 `last_verified_event_seq` 关系；契约矩阵 #33 `DecisionGap` 与实现 `DecisionMissing`。
5. 异常分类精度：`CoreLoop` 构造/step 的 `bad_alloc` 在 `catch(std::exception)` 中被归类为 `MarkerConfig`/`StepException`，而非 `ResourceFailure`。
6. 测试注入边界：allocation seam 仅在 `execute` 起点注入一次；mid-replay `bad_alloc` 由外层 catch 结构性 fail-closed 但未实际注入；无 fuzz/soak；TSan 不可用。

B2A（沿用）：
7. StateDigest `core_sequence` 语义（本步序号 vs 累计 core sequence）未定义，R2-B3/B4 前须先明确。
8. `shutdown()` 失败未写入 `last_error_`。
9. Coordinator 等待期间阻塞 `snapshot/shutdown`（有界）；OOM 未统一归为 `Faulted`。
10. Digest 编码/Admission/ACK 失败缺少确定性注入 seam。

## 9. 本阶段未实现

- 未重构 Replay Engine。
- 未修改已封板 Journal 线格式。
- 未实现 R2-B4。
- 未实现 RecoveryCertificate。
- 未实现 JournaledDispatchGate。
- 未接入真实 CTP。
- 未修改 PROJECT 01。
- 未 push、未 reset、未 clean、未强制覆盖 tag。

## 10. 对 R2-B4 的前置要求

- 仅可将封板后的 `ReplayResult` 作为“内部已验证前缀”使用；不得据此产生 Ready/DispatchEligible/RecoveryCertificate。
- 不得将 CRC32 解释为外部真实性；必须以可信 `expected_identity`/`expected_config`/`expected_run_id` 或更强机制钉住身份。
- 必须先定义 StateDigest `core_sequence` 语义并复核 §8 的 P3 项。
- 必须保持：不覆盖生产 CoreLoop、不发送/撤单真实委托、不修改 Journal 文件、不进入 R3/R4。

## 11. 封板前一致性核查

| # | 核查 | 结论 |
|---|---|---|
| 1 | 最终源码与验收报告 SHA256 对应 | PASS（§4 与修复报告逐项一致） |
| 2 | 最新 P2 修复存在 | PASS（`core_replay.cpp:802-815` 严格策略 → Failed） |
| 3 | 对应测试存在且未禁用 | PASS（48 + 40 用例，无跳过） |
| 4 | 失败时 `state_view` 不可接管 | PASS（`fail()`/`resource_failure()` 均 `state_view.reset()`，`diagnostic_only=true`） |
| 5 | 严格 DigestCoverageGap 返回 Failed | PASS |
| 6 | Input-only 不授予 Ready/发送资格 | PASS（无 Ready/Dispatch 字段/API） |
| 7 | 构建目标含正式 Replay 实现 | PASS（CMake 两库与测试均注册 `core_replay.cpp`/`core_replay_tests.cpp`） |
| 8 | 无测试专用宏绕过生产检查 | PASS（`P03_TESTING` 仅分配失败注入 seam，生产构建编译剔除） |
| 9 | 未误改 C1/C2/C3、CoreLoop、OMS/Risk/Funds | PASS（无既有生产源码 tracked 改动） |
| 10 | CMake/源码/文档/证据无矛盾 | PASS（B2A 历史验收与修复报告关系已在 §3 说明） |

## 12. 封板后工作区剩余修改

- 未跟踪 `.idea/`（IDE 配置，不进入版本库）。
- 未跟踪 `project03/tests/test_header_compile.cpp`（未注册于 CMake 的临时头文件编译探针，不进入版本库）。
- `project03/evidence-local/**` 由 `.gitignore` 忽略，不进入版本库。

以上文件均未被删除或修改，仅保持未跟踪状态。
