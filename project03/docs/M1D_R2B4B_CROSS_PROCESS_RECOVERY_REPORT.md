# M1D-R2B4B 跨进程 Journal 崩溃恢复实施报告

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R2B4B-FINAL-IMPLEMENTATION-CLOSEOUT`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
范围：B4B 实施收尾、Debug/Release/MSVC ASan 全量验证、证据整理。**未重新实施已通过的 20 个 E2E 用例；未进入 B4C/R3/R4/R5；未 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- 授权范围内的 20 个 B4B 端到端用例全部通过；Debug、Release、MSVC ASan 三套全量 CTest 均为 **720/720 PASS**，exit 0。
- 未发现 P0；未发现新增 P1。
- 条件：B4A 的 30 窗口矩阵中仍有若干窗口未在 B4B 执行（见 §12），且进程终止不等于掉电、TSan 不可用、强制终止的 Producer 不经过 ASan 退出检查。B4C 独立验收必须先独立复核这些未覆盖项，或书面接受其风险。

---

## 1. Git 基线、修改范围

| 项 | 实测 |
|---|---|
| 分支 | `main` |
| HEAD | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| annotated tag | `project03-m1d-r2b3b-sealed` |
| tag 解析 commit | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| origin/main | `104fb5e`（HEAD 领先 1 个提交，未 push） |
| tracked 修改 | `project03/CMakeLists.txt`、`project03/include/p03/journal_coordinator.hpp`、`project03/src/journal_coordinator.cpp` |
| 新增未跟踪 | `tests/r2b4b_common.hpp`、`r2b4b_producer.cpp`、`r2b4b_recovery.cpp`、`r2b4b_recovery_tests.cpp` |
| 保留的用户/历史未跟踪 | `.idea/`、`docs/M1D_R2B4A_END_TO_END_RECOVERY_CONTRACT.md`、`tests/test_header_compile.cpp` |
| diff 检查 | `git diff --check` 为空 |

未修改 Journal 线格式、C1/C2/C3、CoreLoop/OMS/Risk/Funds、V1.1/ADR。未实现 RecoveryCertificate、JournaledDispatchGate、真实 CTP。

核心源码 SHA256（本轮实测）：

```text
91739BBEC5C6F1F4A67723E161AB5CCFBFDBB2AB9A67A810D155972C0C50F5B5  project03/CMakeLists.txt
D5FC31623E6F24979C84DE125A3EAB532FD75700686244EB5ED335572AC067D4  project03/include/p03/journal_coordinator.hpp
EAD8859AE1D37B8099D95CC64A08E572698002602F9B07164F1FFA4BE47502E7  project03/src/journal_coordinator.cpp
B72725E0108C3A9648A57796A0506F5F8B76C31127B049F92B9F94EBAA321E0A  project03/tests/r2b4b_common.hpp
3449CAD4C27226F2817D4D750D9298C773E7AC66C9C786C7725339D8AF37CCC3  project03/tests/r2b4b_producer.cpp
B2D7D0CC119F4F46000607BF01B67724A7ACB65A09A1F9A410BF6AC15EBFC225  project03/tests/r2b4b_recovery.cpp
777ED3A905F6702340C5CFD033EA3A1FFC020DE14A47EDCAB48A805F28BFF48E  project03/tests/r2b4b_recovery_tests.cpp
B13BF9EF7D0515DC2BAF355612DD80EA0BA8E0C5CBD51F9CCF55CF320135F45B  project03/src/core_replay.cpp（封板字节，未改）
18F73CF0C1F4BE57557A0A212C4B5A0F41722FA7946A201D7AF7062FFE13CBA7  project03/src/journal_scan.cpp（未改）
EDDDDA4590974C5B97643E5BF22016A7BFDA199AA66546FBB888F0DBA009E771  project03/src/journal_worker.cpp（未改）
613FA547668F490A9EF52F5EF0013E22FE4CDF8D36E5A380D7827B8CC8F2F4C3  project03/src/business_journal_codec.cpp（未改）
```

---

## 2. 真实跨进程测试架构

三进程/两子进程结构：

1. **Test Controller**：`p03_tests` 中的 20 个 `R2B4B_*` 用例。创建唯一临时目录，启动 Producer，等待 phase，按 `TerminateProcess(0xC3E0)` 终止并校验退出码；随后启动独立 Recovery，比较 sidecar、R1、ReplayResult、Journal SHA256 与目录条目。
2. **Producer Child**：`p03_r2b4b_producer.exe`，链接 `p03_core` + `p03_persistence_test` + `P03_TESTING`。使用真实 `JournalCoordinator` / `JournalWorker` / `JournalWriter` / `JournalFile` / B1 Codec 写真实 Journal。
3. **Recovery Child**：`p03_r2b4b_recovery.exe`，链接 `p03_core` + 生产 `p03_persistence`，**不定义 `P03_TESTING`**。只读打开 Journal，调用 `journal_scan_file` 与 `replay_journal_file`，输出结构化结果。

隔离边界：

- Journal 目录只放原始 Journal；phase/sidecar/recovery result 均放在独立 `obs/` 目录。
- Controller 不把 sidecar 路径传给 Recovery；Recovery CLI 只有 journal、out、mode、digest policy、expected pins、scan limit。
- 不使用共享内存、旧进程句柄、静态缓存或 sidecar 重建业务状态。
- 所有子进程启动、phase、terminate、recovery 退出均有 15s/30s/5s 上限；crash 用例 CTest `RUN_SERIAL TIMEOUT 120`。

执行链：

```text
Controller
  -> Producer(真实 Coordinator/Worker/Writer/File/Codec)
  -> 真实 Journal 文件 + phase + sidecar
  -> TerminateProcess(0xC3E0) 或正常 shutdown
  -> Recovery(新进程, 只读)
       -> journal_scan_file (R1)
       -> replay_journal_file (B3B: 同 buffer scan + B1 decode)
       -> ReplayResult + canonical + scan facts
  -> Controller 比较 sidecar / R1 / Replay / SHA256 / 目录条目
```

---

## 3. Test-only Coordinator Hook 隔离

实现位置：

- `journal_coordinator.hpp`：`CoordinatorCheckpointFacts`、`CoordinatorCheckpointHook`、`CoordinatorConfig::checkpoint_hook` 全部位于 `#ifdef P03_TESTING`。
- `journal_coordinator.cpp`：成员、初始化和全部 checkpoint 调用均位于 `#ifdef P03_TESTING`。
- 默认 `checkpoint_hook` 为空；生产编译中调用点被预处理剔除。

隔离证据：

| 目标 | 生成项目中的 `P03_TESTING` |
|---|---|
| `p03_persistence`（生产） | 无 |
| `p03_r2b4b_recovery`（生产 Replay） | 无 |
| `p03_persistence_test` | 有（PRIVATE） |
| `p03_tests` | 有（PRIVATE） |
| `p03_r2b4b_producer` | 有（PRIVATE） |

`P03_TESTING` 为 `PRIVATE`，不通过链接传播到生产 `p03_persistence`。Recovery 使用生产 `p03_persistence`，不暴露 hook。

语义核查：

- Hook 只观察既有阶段，不改变 TxInput Durable+ACK → Step → Decision 顺序。
- 不新增生产线程；不绕过 Durable/ACK；不打开发送路径。
- Hook 在 Coordinator 已持有 `impl_->mutex_` 时调用；Producer hook 只写 sidecar/phase 后阻塞。它不调用 `snapshot()`，避免对同一 mutex 重入。
- Producer 的 shared sidecar mutex 与 Coordinator mutex 无嵌套环；PartialWriteIo 也不持有 Coordinator mutex。
- 生产默认构建没有测试控制能力；测试 hook 仅存在于测试目标。

未发现测试宏泄漏或生产行为改变；该项无 P0/P1。

---

## 4. 20 个端到端用例与实际结果

`ctest -L R2B4B`：Debug/Release/ASan 三套均 **20/20 PASS**。

| # | 用例 | 实际结果 |
|---|---|---|
| 1 | `R2B4B_marker_only` | MarkerOnly；初始 canonical；SHA/目录不变 |
| 2 | `R2B4B_marker_durable_crash_equals_marker_only_bytes` | Marker ACK 后终止；字节与正常 Marker-only 相同；MarkerOnly |
| 3 | `R2B4B_single_transaction_complete` | 1 事务 Complete；Decision 验证 |
| 4 | `R2B4B_multi_transaction_complete` | 3 事务 Complete；canonical 一致 |
| 5 | `R2B4B_multi_transaction_with_digest` | 3 事务 + 3 Digest Complete；digest_verified=3 |
| 6 | `R2B4B_normal_shutdown_then_new_process_replay` | 正常 shutdown 后新进程 Replay Complete |
| 7 | `R2B4B_input_partial_write_tail_incomplete` | 2 完整事务 + 部分 I3；R1 TailIncomplete；Replay Partial prefix 2 |
| 8 | `R2B4B_input_durable_acked_step_file_equivalence` | I durable / I ACK / Step 三窗口 Journal 字节完全相同；Replay 相同；sidecar 区分阶段 |
| 9 | `R2B4B_input_only_strict_opt_in_and_required_digest` | 严格 Partial prefix 2；opt-in Partial applied 3；严格 Digest Failed/DigestCoverageGap |
| 10 | `R2B4B_decision_durable_then_crash` | D3 ACK 后终止；Complete；字节与正常 multi 相同 |
| 11 | `R2B4B_digest_durable_then_crash` | G3 ACK 后终止；Complete + 3 Digest；字节与正常 multi_digest 相同 |
| 12 | `R2B4B_complete_transactions_with_incomplete_digest_tail` | 3 Decision + 部分 G3；Partial；digest_records=2/verified=2/gap；严格 Digest Failed |
| 13 | `R2B4B_event_sequence_vs_journal_record_sequence` | scan verified_sequence=10，业务 event_seq=3；证明二者分离 |
| 14 | `R2B4B_wrong_expected_identity` | Failed/IdentityMismatch；无 state_view |
| 15 | `R2B4B_wrong_expected_config` | Failed/ConfigMismatch；无 state_view |
| 16 | `R2B4B_wrong_expected_run_id` | Failed/IdentityMismatch（marker.run_id）；无 state_view |
| 17 | `R2B4B_digest_mismatch_mutation` | 副本篡改 Digest CRC；Failed/DigestMismatch |
| 18 | `R2B4B_digest_core_sequence_zero_semantics` | 第二事件 core_sequence=0 时 Complete；改为 1 时 Failed/DigestMismatch |
| 19 | `R2B4B_corrupt_batch_no_takeover_state` | 副本破坏 CRC；R1 Corrupt；Replay Failed/JournalScan；无 state_view |
| 20 | `R2B4B_marker_partial_write_no_marker_state` | 部分 Marker；R1 TailIncomplete；Replay Failed/MissingMarker；无 state_view |

补充覆盖：用例 2/5/8/10/11/12/18/20 同时覆盖了文件等价、mutation、partial-write 与无接管状态等边界。

---

## 5. 故障窗口与证据类别

### 5.1 真正通过 checkpoint 冻结的窗口

| 窗口 | 证据 |
|---|---|
| Marker Durable+ACK 后 | `marker_durable_acked` hook；进程阻塞后被 terminate |
| Input Durable 发布后、ACK 前 | `input_durable_before_ack` |
| Input ACK 后、Step 前 | `input_acked_before_step` |
| Step 后、Decision 前 | `step_applied_before_decision` |
| Decision Durable+ACK 后 | `decision_durable_acked` |
| StateDigest Durable+ACK 后 | `digest_durable_acked` |

这些窗口由真实 Coordinator 执行到对应阶段后冻结；Journal 由真实 Worker/Writer 产生。手工 crash 证据（`input_acked_before_step`）退出码 **50144 = 0xC3E0**，sidecar 显示 `input_durable=1, input_acknowledged=1, step_applied=0`，Recovery 为 Partial prefix 2、`input_only_tail=1`、`input_only_applied=0`。

### 5.2 通过真实 IO 注入的部分写入

| 窗口 | 证据 |
|---|---|
| Marker 部分写入 | `marker_partial`：真实 Win32 IO 写前缀后阻塞；R1 TailIncomplete |
| Input 部分写入 | `input_partial`：2 完整事务后 I3 部分写入；R1 TailIncomplete |
| Digest 部分写入 | `digest_partial`：3 Decision 后 G3 部分写入；Partial + Digest 覆盖缺口 |

这些是测试 IO seam 注入的部分写入，**不是自然掉电/torn write**。

### 5.3 通过文件等价声明的窗口

| 等价组 | 结论 |
|---|---|
| Marker durable crash vs 正常 Marker-only | Journal 字节相同；Replay 相同；sidecar 才能区分 ACK |
| Input durable vs Input ACK vs Step 后 | Journal 字节完全相同；Recovery 结果完全相同；sidecar 阶段不同 |
| Decision durable crash vs 正常 multi | 字节相同；Replay 相同；sidecar 区分 decision ACK |
| Digest durable crash vs 正常 multi_digest | 字节相同；Replay 相同；sidecar 区分 digest ACK |

### 5.4 通过文件副本 mutation 覆盖

| 场景 | 结果 |
|---|---|
| Digest `canonical_crc32` 篡改 | Failed/DigestMismatch |
| Digest `core_sequence` 篡改（0→1） | Failed/DigestMismatch |
| Batch CRC 破坏 | R1 Corrupt；Replay Failed/JournalScan |
| 错 identity / config / run_id | Failed/IdentityMismatch / ConfigMismatch / IdentityMismatch |

Mutation 只修改副本，未修改 Producer 原始 Journal。

### 5.5 未覆盖窗口

见 §12。未把未执行项写成已覆盖。

---

## 6. Owner ACK 不可由文件反推

`R2B4B_input_durable_acked_step_file_equivalence` 明确证明：

- `input_durable_before_ack`、`input_acked_before_step`、`step_before_decision` 三个旧进程产生**逐字节相同的 Journal**。
- Recovery 对三者给出相同的 Strict Partial 结果（prefix 2，`input_only_tail=true`，`input_only_applied=false`）。
- 只有 Producer sidecar 能区分 Durable、Owner ACK、Step 是否发生。

因此：

- 新进程看到相同文件字节，不能推出旧进程曾收到 Owner ACK。
- `ReplayResult.uncertainty.durable_ack_not_reconstructible=true`；Recovery 输出没有 ACK 字段。
- `Complete` 只表示内部前缀重放完整，不表示 ACK、durable 历史或外部交易真值。
- 进程崩溃测试不是掉电持久性测试；`FlushFileBuffers` 成功不等于硬件落盘。

Decision/Digest durable 与正常 shutdown 的字节等价进一步证明：文件完整可解析不代表旧进程的 ACK 历史。

---

## 7. Sidecar 与 Journal / Recovery 的证据隔离

- **Journal**：恢复输入，仅由 Producer 真实 Coordinator 产生。
- **Sidecar**：Producer 进程内测试证据（阶段、Durable/ACK/Step 标志、canonical、counts）；只供 Controller 比较。
- **RecoveryResult**：Recovery 新进程仅从 Journal 独立重建的结果。

隔离事实：

- Recovery CLI 不含 `--sidecar`；`r2b4b_recovery.cpp` 不调用 sidecar 解析函数。
- Sidecar 放在 `obs/`，Recovery 只接收 Journal 路径与 Replay options。
- Recovery 输出写到 `obs/`，不在 Journal 目录创建/修改文件。
- 正常/崩溃用例断言 Recovery 前后原始 Journal SHA256 不变、Journal 目录条目不变；mutation 用例断言原始 Journal 与副本 SHA256 均不变。
- 手工证据：`multi_digest` Journal SHA256 恢复前后一致；`input_acked_before_step` 崩溃文件恢复前后一致。

Sidecar 只是测试 Oracle/旧进程诊断，不具备跨崩溃真实性或原子性，也不是生产恢复授权。

---

## 8. `replay_journal_file` 文件读取安全边界

实际实现（`src/core_replay.cpp`）：

- `CreateFileW(GENERIC_READ, share mode 0, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN)`，只读、独占。
- 读前 `GetFileSizeEx`，超过 `scan_limits.max_file_bytes` 返回 `FileTooLarge`。
- 按 1 MiB 分块读取；`ReadFile` 失败 → `ReadFailed`；读到 0 → `ZeroProgress`；超长 → `ReadFailed`。
- 读后重新检查文件大小与 `LastWriteTime`；不一致 → `UnstableInput`，清空 bytes，不返回可信结果。
- 同一 `bytes` buffer 上交 `journal_scan_bytes`，再按 `scan.complete_bytes` 只解码完整前缀；scan 与 decode 使用同一受控输入。
- 不写、不截断、不修复、不删除；`TailIncomplete`/`Corrupt` 等语义保留。

与 `journal_scan_file` 的差异：

| 项 | `journal_scan_file` | `replay_journal_file` |
|---|---|---|
| 打开方式 | GENERIC_READ + share 0 | 相同 |
| 大小上限 | 有 | 有 |
| 分块读取 | `JournalScanSource`，1 MiB | 自己的 `read_journal_file`，1 MiB |
| 稳定性检查 | `size()` + `stable()` | 读前 size + 读后 size/write-time |
| 扫描核心 | `journal_scan_bytes` | `journal_scan_bytes` |
| 错误映射 | 直接返回 `ReadFailed/ZeroProgress/UnstableInput` | 非 AllocationFailure/FileTooLarge 统一为 `ReplayFailure::JournalScan`，具体 `JournalScanStatus` 保留在 `tail.scan_status` |
| 写/修复 | 无 | 无 |

结论：`replay_journal_file` 不直接复用 `journal_scan_file` 的文件包装，但复用同一 `journal_scan_bytes` 扫描核心，并在同一 buffer 上 scan+decode；不存在“仅因同 buffer 就宣称等价”的过度声明。未发现可达 P0/P1。

残余 P3：

- Recovery 先调用 `journal_scan_file`，再调用 `replay_journal_file`；两次独立打开。若文件在两次调用之间被外部修改，补充的 R1 字段与 Replay 自身 tail 字段可能来自不同字节快照。`ReplayResult` 内部的 scan/decode 仍同 buffer 自洽；B4B 中 Producer 已退出，未触发该竞争。
- `UnstableInput`/`ZeroProgress` 在 `ReplayFailure` 层被折叠为 `JournalScan`，仅靠 `tail.scan_status` 区分；调用方必须查看 tail，不能只看 failure。

---

## 9. Debug / Release / MSVC ASan 全量验证

所有运行均使用真实退出码；中断运行不计 PASS。

| 配置 | 实际命令 | 构建 exit | CTest | 聚合 | 聚合 stderr | warning C / error |
|---|---|---|---|---|---|---|
| Debug | `cmake -S project03 -B project03/build -G "Visual Studio 17 2022" -DCMAKE_BUILD_TYPE=Debug`；`cmake --build project03/build --config Debug`；`ctest --test-dir project03/build -C Debug --output-on-failure` | 0 | **720/720 PASS**，exit 0 | 718 cases / 0 failed / 98,778 checks，exit 0 | 0 字节 | 0 / 0 |
| Release（fresh `%TEMP%`） | `cmake -S project03 -B <temp> -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release`；`cmake --build <temp> --config Release -- /m /v:minimal`；`ctest --test-dir <temp> -C Release --output-on-failure` | 0 | **720/720 PASS**，exit 0 | 718 / 0 / 98,794，exit 0 | 0 字节 | 0 / 0 |
| MSVC ASan（fresh `%TEMP%`，RelWithDebInfo） | `-DCMAKE_CXX_FLAGS="/fsanitize=address /Zi" -DCMAKE_EXE_LINKER_FLAGS="/INCREMENTAL:NO"`；`PATH` 加 `…\MSVC\14.44.35207\bin\Hostx64\x64`；`ASAN_OPTIONS=abort_on_error=1`；CTest RelWithDebInfo | 0 | **720/720 PASS**，exit 0 | 718 / 0 / 98,788，exit 0 | 0 字节 | 0 / 0 |

- ASan 生成项目确认 `/fsanitize=address` 出现在 `p03_core`、`p03_persistence`、`p03_persistence_test`、`p03_tests`、producer、recovery。
- `p03_tests.exe` 依赖 `clang_rt.asan_dynamic-x86_64.dll`，运行 PATH 正确。
- `ctest_asan.log`、`aggregate_asan.stdout/stderr` 无 `AddressSanitizer`、UAF、越界标记；stderr 0 字节。
- 三配置均 `/W4 /WX /permissive- /utf-8 /std:c++20`；`warning C`=0、`error C`=0、`error LNK`=0。
- **限制**：B4B crash 用例中的 Producer 被 `TerminateProcess` 强制终止，不会执行 ASan 退出期检查；ASan 主要覆盖 Controller、Recovery 与正常退出的子进程。该限制如实记录，不夸大为“crash Producer 全量 ASan 通过”。
- TSan 不可用（MSVC 不提供，环境无 clang++/g++/clang-cl/WSL 发行版）；未执行 TSan。

证据目录：

```text
project03/evidence-local/r2b4b/20261212_debug/
project03/evidence-local/r2b4b/20261212_release/
project03/evidence-local/r2b4b/20261212_asan/
project03/evidence-local/r2b4b/20261212_artifacts/
project03/evidence-local/r2b4b/20261212_crash_artifact/
project03/evidence-local/r2b4b/20261212/
```

包含 configure/build/ctest/aggregate 日志、stderr、ASan 环境、compiler flags、`P03_TESTING` 隔离、link boundary、binary dependents、源码/产物 SHA256、run status。

---

## 10. 回归范围

全量 CTest 已包含并通过以下专项；源码未变化，未重复单独运行：

| 专项 | 状态 |
|---|---|
| B4B E2E | 20/20（三配置） |
| Replay | 48/48 |
| Coordinator | 40/40 |
| Scanner | 26/26 |
| Codec | 20/20 |
| Worker / E2/E3/E4 | 70/70 |
| Admission + Queue | 23/23 |
| C1/C2（Format/Writer/File/C2D） | 110/110 |
| Worker death | 2/2 |

聚焦数字与全量一致；全量 720 = 718 `p03_tests` 用例 + 2 个独立 death test。

---

## 11. 零外部发送与只读性

结构性证明：

- Producer 只链接 `p03_core` + `p03_persistence_test`；Recovery 只链接 `p03_core` + `p03_persistence`。
- 两者都不链接 `p03_localsim`、CTP/SDK、socket 库；`dumpbin /dependents` 仅显示 KERNEL32、CRT 等。
- `p03_r2b4b_recovery.exe` 不定义 `P03_TESTING`。
- ReplayResult 的 `external_effects`、`certificate_generated`、`dispatch_gate_touched` 恒为 false；所有用例断言。
- 未生成 RecoveryCertificate；未打开 DispatchGate；未调用任何下单/撤单接口。

边界：当前没有运行时发送计数器，零发送是链接边界 + 源码审计 + 结果标志的结构性证明，不是运行时计数证明；不证明未来新增发送路径的安全性，也不证明外部交易状态。

---

## 12. P0/P1/P2/P3

### P0

无。

### P1

授权范围内未发现新增 P1。B4A P1-1..P1-5 的证据：

- P1-1 未 Durable 输入进入 Step：Coordinator 顺序由现有源码保证；crash sidecar 显示 input_durable/ack/step 阶段；未发现 step-before-ACK。
- P1-2 事务关联错误仍 Complete：DecisionAssociation/DecisionMismatch 在 B3B 已 Failed；B4B 错误 pin/digest mutation 不 Complete。
- P1-3 DigestCoverageGap 绕过：opt-in Input-only + RequireForEveryEvent → Failed/DigestCoverageGap，`state_view=nullptr`。
- P1-4 崩溃后错误 CoreState：完整事务 canonical 与独立 expected-from-script/sidecar 一致。
- P1-5 部分状态被提升为可接管：所有 Failed 用例 `state_view` 缺失、`diagnostic_only=true`；Partial 只读前缀。

### P2

1. 进程崩溃 ≠ 物理掉电；未做 torn write/内核崩溃/文件系统崩溃。
2. `expected_identity/config/run_id` 是 harness pins，不是受信生产身份来源；CRC32 非密码学认证。
3. TSan 不可用；无 Soak/SLA；全量重放无 Snapshot。
4. `canonical_state()` 实现定义，只做同构建比较。
5. 当前 Coordinator/CoreLoop 只接受 synthetic fixture，不是真实账户/CTP 配置。
6. 强制终止的 Producer 不执行 ASan 退出检查；ASan 不覆盖该退出路径。
7. 真实外部交易状态、RecoveryCertificate、JournaledDispatchGate、CTP 未实现。

### P3

1. `replay_journal_file` 使用独立 `read_journal_file`，未直接复用 `journal_scan_file` 包装；非 AllocationFailure/FileTooLarge 的读取失败折叠为 `JournalScan`，需看 `tail.scan_status`。
2. Recovery 的补充 R1 scan 与 Replay 是两次独立读；并发修改窗口未在 B4B 注入。
3. Coordinator hook 虽仅 `P03_TESTING`，但确实修改了生产头/源文件；依赖 `PRIVATE` 编译定义隔离。
4. `Input admission 后、Durable 前` 未用精确 Coordinator checkpoint 冻结；现有 worker hook 未纳入 B4B 用例。
5. `journal_scan_file` 未被 `replay_journal_file` 直接调用，二者保护边界近似但不完全同一实现。
6. 零发送仅结构性证明，无运行时计数器。

---

## 13. 尚未覆盖的窗口

以下 B4A 30 窗口项未在 B4B 执行，或只由 B3B/C3 既有测试覆盖，不得计为 B4B 新证据：

- Header 部分写入 / Header 完整未同步 / Header durable 但 Marker 未开始。
- Marker 完整写入但未同步（只覆盖了 Marker 部分写入与 Marker Durable+ACK）。
- Input 完整写入但未同步。
- Input admission 后、Durable 前的精确冻结。
- Decision 部分写入 / Decision 完整写入但未同步。
- Worker Faulted 与 Stop 竞争（C3 既有测试覆盖，B4B 未重跑该窗口）。
- Marker `recovery_epoch/loss_generation/latch_version` 非零的外部 latch 事实（B3B fixture 测试覆盖，B4B 未构造）。
- 多个尾部 Input-only、中间 Input-only、Input-only 后出现 Digest（B3B 覆盖，B4B 未重跑）。
- 中途重放失败（B3B 覆盖，B4B 未重跑）。
- 并发修改/UnstableInput 的真实文件 E2E。
- 真实掉电、torn write、内核/文件系统崩溃。
- TSan、长期 Soak、恢复耗时 SLA。
- 跨编译器/跨平台 canonical 逐字节一致性。
- 真实 CTP、外部委托/成交/持仓/资金对账、RecoveryCertificate、DispatchGate。

这些缺口是 B4C 或后续授权的范围，不是本轮 B4B 20 用例的已覆盖证据。

---

## 14. 是否具备 R2-B4C 独立验收条件

**具备，但为条件性具备。**

- 具备：20 个 B4B E2E 与 Debug/Release/ASan 全量 720/720 均有真实 exit 0、完整日志；用例内断言 Journal SHA256 与目录条目不变，代表性正常/崩溃产物 SHA256 已落盘；sidecar/Recovery 隔离与只读证据完整；未发现 P0/P1。
- 条件：B4C 必须独立复核 §13 未覆盖窗口，决定补测或书面接受；不得把进程终止写成掉电恢复，不得把 sidecar 当作 Recovery 输入，不得把 CRC32 写成真实性认证。
- B4C 不应需要修改生产源码；若发现 P0/P1，按独立授权处理。

---

## 15. 最终判定

**CONDITIONAL PASS。**

授权范围内的 B4B 20 个真实跨进程 E2E 与三配置全量验证全部通过；无 P0/P1。条件来自未覆盖窗口、无 TSan、进程终止非掉电、强制终止 Producer 的 ASan 限制，以及 harness identity pin 的非受信性质。完成本轮后暂停，不进入 B4C/R3/R4/R5；未 commit/push/reset/clean。
