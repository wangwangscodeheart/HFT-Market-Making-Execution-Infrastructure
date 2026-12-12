# M1D R2 条件性封板记录（跨进程内部恢复）

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R2B4D-CONDITIONAL-SEAL`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：R2-B4 条件性封板、剩余风险登记、本地 Git 里程碑收口。**不授权 R3/R4/R5 实施；不宣称生产恢复系统完成。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- 已完成 R2 条件性封板准备：封板文件集稳定、B4C 验收源码 SHA 一致、无新增 P0/P1。
- 封板范围仅限：**R2-B4B 真实跨进程 E2E + R2 内部已验证前缀恢复能力**。
- 不包含：真实掉电恢复、生产级静态文件快照协议、受信身份认证、外部订单/成交/持仓/资金对账、RecoveryCertificate、DispatchGate、真实 CTP。
- 建议的 annotated tag：`project03-m1d-r2-conditional-sealed`。
- 由于 Git commit hash 无法在提交内容中自引用，最终 commit/tag 的精确对象 ID 以 annotated tag 消息和 `project03/evidence-local/r2b4d/seal_objects.txt` 为准；本报告记录预提交清单与最终对象解析方式。

---

## 1. 封板前 Git 现场

| 项 | 实测 |
|---|---|
| root | `D:/HFT Market Making & Execution Infrastructure` |
| branch | `main` |
| 封板前 HEAD | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| origin/main | `104fb5e6c00234ef8901235a72896035804a2c77` |
| 已有 B3B tag | `project03-m1d-r2b3b-sealed` |
| B3B tag 解析 | `a9f6a280015509f8e8a5393de359e09e3ce5ebd6` |
| 拟用 B4D tag | `project03-m1d-r2-conditional-sealed` |
| 同名 tag 是否存在 | 否 |
| 暂存区 | 空 |
| tracked 修改 | `project03/CMakeLists.txt`、`journal_coordinator.hpp`、`journal_coordinator.cpp` |
| 未跟踪用户/历史文件 | `.idea/`、`tests/test_header_compile.cpp`、B4A/B4B/B4C 文档、B4B 四个测试文件 |

未使用 `git add .`、`git add -A`、reset、clean、restore、force push 或 force tag。

---

## 2. 精确封板文件集与 SHA256

封板提交显式包含以下文件（不含 `.idea/`、`test_header_compile.cpp`、evidence-local、构建产物）：

```text
91739BBEC5C6F1F4A67723E161AB5CCFBFDBB2AB9A67A810D155972C0C50F5B5  project03/CMakeLists.txt
A6A02ED1E07F8584B09671719C1D4A111BEDEE36D5E5E846DAB9DF351B48E9D7  project03/docs/M1D_R2B4A_END_TO_END_RECOVERY_CONTRACT.md
0B17AD89EF5378715D99A28BE3B4255DA490517ADDACCC62187D251AFA5B0284  project03/docs/M1D_R2B4B_CROSS_PROCESS_RECOVERY_REPORT.md
13BBD9ACD507555AD5F43B55BF6B3FBF4C572119F2812E4D041B4149FAD40038  project03/docs/M1D_R2B4C_FINAL_ACCEPTANCE.md
D5FC31623E6F24979C84DE125A3EAB532FD75700686244EB5ED335572AC067D4  project03/include/p03/journal_coordinator.hpp
EAD8859AE1D37B8099D95CC64A08E572698002602F9B07164F1FFA4BE47502E7  project03/src/journal_coordinator.cpp
B72725E0108C3A9648A57796A0506F5F8B76C31127B049F92B9F94EBAA321E0A  project03/tests/r2b4b_common.hpp
3449CAD4C27226F2817D4D750D9298C773E7AC66C9C786C7725339D8AF37CCC3  project03/tests/r2b4b_producer.cpp
B2D7D0CC119F4F46000607BF01B67724A7ACB65A09A1F9A410BF6AC15EBFC225  project03/tests/r2b4b_recovery.cpp
777ED3A905F6702340C5CFD033EA3A1FFC020DE14A47EDCAB48A805F28BFF48E  project03/tests/r2b4b_recovery_tests.cpp
```

预提交清单 SHA256（对以上 10 行按路径排序后计算，排除本报告自身以避免自引用）：

```text
06587BF52520DD8BA016112D35524619AAC3E31138BBDD5DD6AD6A3B4600D56E
```

本报告将随封板提交一起纳入；报告自身的 SHA256 不嵌入本文件，记录在 annotated tag 消息与 `project03/evidence-local/r2b4d/seal_objects.txt`。

---

## 3. B4B/B4C 验收证据

| 项 | 结果 |
|---|---|
| B4B E2E（当前源码复跑） | 20/20 PASS，exit 0 |
| B4C 语义专项复跑 | 6/6 PASS |
| Debug 全量 | 720/720 PASS，exit 0；718 cases / 0 failed / 98,778 assertions |
| Release 全量 | 720/720 PASS，exit 0；718 / 0 / 98,794 |
| MSVC ASan 全量 | 720/720 PASS，exit 0；718 / 0 / 98,788；stderr 0；无 ASan marker |
| `/W4 /WX` | 三配置 warning C=0、error C=0、error LNK=0 |
| 源码漂移 | 与 B4B/B4C SHA256 一致，无漂移 |

独立关键证据：

- 三 ACK 窗口 Journal SHA256 完全相同：`0117D47AB6D29DEB563746385718CE86B3F0AC7B8D05BA37AFD33A49AE066F4B`；Producer exit 均为 `50144 = 0xC3E0`。
- Decision Durable 与正常 multi 字节相同：`BCDDF72AB880C479FF033D66FCFAF55C6D2CFBA376D6EB322A841FC3C66CE0BB`。
- Digest Durable 与正常 multi_digest 字节相同：`2DD5E56CADC2BF279458D321131300EEF25669A13C30612CC1DC0205675CB044`。
- Input-only opt-in：Partial，applied_steps=3，decision_verified=2，input_only_applied=1，step_outcome_recorded=0。
- RequireForEveryEvent：Failed/DigestCoverageGap，`state_view=nullptr`，`diagnostic_only=true`。
- 错 identity/config/run_id：IdentityMismatch / ConfigMismatch / IdentityMismatch，均无 state_view。
- 文件级 probe：missing→ReadFailed、0 字节→InvalidHeader、header-only→EmptyJournal/MissingMarker，均 fail-closed。

未发现已报告的新 P0/P1。

---

## 4. 30 个故障窗口的封板覆盖范围

完整逐项矩阵见 `M1D_R2B4C_FINAL_ACCEPTANCE.md` §4。封板接受的边界是：

- **Direct（A）**：#4、#6、#8、#10、#11、#12、#15、#16、#17、#19、#20、#27、#28、#29a。
- **Equivalent（B）**：#5、#7、#9、#14。
- **Mutation（C）**：#21、#25、#29b、#30（Digest 中途变体）。
- **Uncovered（D）**：#1(Producer create-failure)、#2、#3(Producer-side)、#13、#18、#22、#23、#24、#26(Marker day/anchor 变体)、#30(Decision 字段变体)。

关键区分：

- Equivalent 不是 Direct：只证明可验证文件前缀等价，不能恢复旧进程 ACK/sync/step 事实。
- Mutation 不是自然崩溃：只证明副本篡改下的 fail-closed。
- Uncovered 不计为通过。部分 Uncovered 由既有 C1/C2/C3/B3B 测试支持，但不是 B4B 新证据。
- 未发现某个 Uncovered 项能导致“错误 Complete 且可接管 state_view”的已知放行路径；但这些项限制了“30/30 全量直接验证”的声明。若后续发现可接管状态错误放行，必须停止封板并回到 B4C。

---

## 5. 安全不变量最终确认

| # | 不变量 | 状态 | 证据 |
|---|---|---|---|
| 1 | TxInput 未 Durable+ACK 不允许生产 Step | 保持 | Coordinator 顺序；B4B checkpoint 与 `CORE_REPLAY`/Coordinator 测试 |
| 2 | Recovery 只按可信 Journal 前缀重放 | 保持 | `replay_journal_file` 使用 `scan.complete_bytes`；B4B Recovery 独立读文件 |
| 3 | Input-only 默认不应用 | 保持 | `EvidenceStrict`；B4B strict Partial |
| 4 | RequireForEveryEvent 缺 Digest 必须 Failed | 保持 | B4B/B3B `DigestCoverageGap`，state_view 清空 |
| 5 | Failed 不暴露可接管 `state_view` | 保持 | `fail()/resource_failure()`；B4B 错 pin/digest/CRC 用例 |
| 6 | 内部 Replay 不调用 CTP | 保持 | 链接边界 + 源码；无 Send/CTP/socket |
| 7 | 不自动发送旧订单 | 保持 | 无发送路径；ReplayResult 无发送资格 |
| 8 | 不自动撤单 | 保持 | 无发送路径 |
| 9 | 不自动清除 Kill/Latch | 保持 | Replay 只读；外部 latch 仅标记不确定性 |
| 10 | 不自动生成 RecoveryCertificate | 保持 | `certificate_generated=false`；未实现 |
| 11 | 不自动开放 DispatchGate | 保持 | `dispatch_gate_touched=false`；未实现 |
| 12 | ReplayResult 不等于外部状态对账 | 保持 | `external_truth_unverified=true`；R3 另行对账 |

未发现真实违反。

---

## 6. 正式接受的限制

### A. 崩溃窗口

接受 §4 的 D 项和 Equivalent/Mutation 的非 Direct 性质；不将其宣称为 30/30 Direct。

### B. 文件快照一致性

本阶段内部恢复保证仅限以下静止输入条件：

1. Producer 已明确退出；
2. Journal 不再被并发修改；
3. Recovery 重新打开文件；
4. 文件在单次 `replay_journal_file` 内由 share 0 + 读后 size/write-time 稳定检查保护。

该条件在 B4B 中由 Controller 调度保证（Producer 退出后才启动 Recovery；Journal 目录独立）。这不是生产级并发文件快照协议；`journal_scan_file` 与 `replay_journal_file` 是两次独立打开，不宣称跨调用原子快照。可能变化的文件不得被判为已证明完整恢复。

### C. Owner ACK

- ACK 是旧进程内事实。
- 完整 Journal 字节不证明 Owner 曾收到 ACK。
- 新进程只能从文件读取业务事实；相同 Journal 输入得到相同 Replay 结论。
- 不得从文件反推 ACK；`durable_ack_not_reconstructible=true`。
- `FlushFileBuffers` 成功不等于物理掉电安全。

### D. 身份真实性

- CRC32 只提供完整/一致校验，不是密码学认证。
- 当前 `expected_identity`、`expected_config`、`expected_run_id` 由测试 Harness 提供，不是生产受信身份来源。
- 自洽外部 Journal 在未 pin 时可能被解析；不得视为受信恢复。
- R3 必须建立受信身份、历史 config/trading day/anchor 和外部对账证据。

### E. 故障测试范围

- `TerminateProcess` 不等于物理掉电；未做 torn write/内核/文件系统崩溃。
- 强制终止 Producer 不执行正常 ASan 退出检查；ASan 不能证明所有内存安全缺陷。
- TSan 未执行（MSVC 不提供；环境无 clang++/g++/clang-cl/WSL 发行版）。
- 未完成长期 Soak、生产恢复耗时 SLA、真实 CTP 恢复验证。

---

## 7. P0/P1/P2/P3

### P0

无。当前无真实发送授权、无 RecoveryCertificate、无 DispatchGate；错身份不会获得真实恢复授权。

### P1

未发现。B4C 已逐项核查未验证 Input、Decision/Digest 冲突、错误 Complete、Failed state 泄漏、文件变化误判、Hook 绕过 Durable/ACK。

### P2

1. 受信身份来源未接入；Harness pins、CRC32 非认证。
2. 进程终止非掉电；无 torn write/文件系统崩溃验证。
3. TSan、Soak、恢复 SLA 缺失。
4. `canonical_state()` 实现定义；只做同构建比较。
5. 仅 synthetic fixture；不是真实账户/CTP 配置。
6. 强制终止 Producer 不经过 ASan 退出检查。
7. 跨 scan/replay 两次读无跨调用原子快照。
8. 无 Digest 的 `Complete` 只证明 Decision 级前缀，不证明 canonical 摘要。

### P3

1. `replay_journal_file` 独立文件包装；`ReadFailed/ZeroProgress/UnstableInput` 折叠为 `JournalScan`，具体状态看 `tail.scan_status`。
2. Recovery 的补充 R1 scan 与 Replay 是两次独立读。
3. Hook 虽 test-only，但修改生产头/源；依赖 `PRIVATE P03_TESTING` 隔离。
4. §4 的 D 项未覆盖。
5. 零发送仅结构性证明，无运行时发送计数器。
6. `decisions_complete` 在 MarkerOnly 为真空真值；`needs_external_reconciliation` 分支相关。

---

## 8. R2 已经证明的能力

- 真实 Producer 使用生产 `JournalCoordinator/Worker/Writer/File/Codec` 生成真实 Journal。
- 独立 Recovery 进程只读 Journal，独立 Scanner/Replay，不读 sidecar。
- 20 个 E2E 覆盖 Marker-only、完整事务、Digest、Input-only、TailIncomplete、关键崩溃窗口、mutation、错误 pin、无接管状态。
- Debug/Release/MSVC ASan 全量 720/720；B4B E2E 20/20；语义专项 6/6。
- ACK 不可由相同 Journal 字节反推；Input Durable/ACK/Step 三窗口字节等价已实测。
- Input-only 默认不应用；opt-in 只重建尾部且标记不确定性；RequireForEveryEvent fail-closed。
- Failed 不暴露 `state_view`；ReplayResult 不产生发送/证书/Gate 权限。
- Journal 只读；恢复前后 SHA256 不变；不自动修复/截断。
- Test-only hook 生产隔离；生产/Recovery 无 `P03_TESTING`。

---

## 9. R2 没有证明的能力

- B4A 30 窗口全部直接覆盖；部分仅 Equivalent/Mutation/Uncovered。
- 生产级并发文件快照/独占静态文件协议。
- 物理掉电、torn write、文件系统崩溃后的持久性。
- 受信运行身份、历史配置/交易日来源、外部订单/成交/持仓/资金对账。
- RecoveryCertificate、JournaledDispatchGate、真实 CTP 恢复。
- TSan 级别的并发无竞态、长期 Soak、生产恢复 SLA。
- 任何“可以真实发送/撤单/重发旧订单”的资格。

---

## 10. R3 必须解决的前置问题

1. 受信运行身份（account/journal/run/WriterEpoch/RecoveryEpoch/LossGeneration）。
2. 历史配置、anchor、trading day 的受信来源与比对。
3. 外部订单状态与未知发送/未确认状态。
4. 外部成交、去重、订单终态与 AuditIncomplete。
5. 持仓与资金对账。
6. LossGeneration/RecoveryEpoch 与外部 latch 的安全语义。
7. RecoveryCertificate 的独立授权与验证流程。
8. JournaledDispatchGate 的独立授权、Kill/Latch、发送前检查。
9. 静止文件快照/单次原子读取协议。
10. 掉电/TSan/Soak/SLA 验证与真实 CTP 恢复演练。

上述项目均不能通过 R2 ReplayResult 自动视为完成。

---

## 11. Git 里程碑

计划使用显式路径暂存 §2 的 10 个文件 + 本报告，共 11 个文件；不包含 `.idea/`、`test_header_compile.cpp`、evidence-local、构建产物。

- commit message：`milestone(project03): conditionally seal M1D R2 end-to-end recovery`
- annotated tag：`project03-m1d-r2-conditional-sealed`
- 不覆盖 `project03-m1d-r2b3b-sealed`；不 push、不 force。
- 因提交内容不能自引用 commit hash，最终 commit/tag 对象 ID 以 tag 消息和 `evidence-local/r2b4d/seal_objects.txt` 为准；预提交清单 SHA256 为 `06587BF52520DD8BA016112D35524619AAC3E31138BBDD5DD6AD6A3B4600D56E`。

```text
Seal commit:  git rev-parse project03-m1d-r2-conditional-sealed^{commit}
Tag object:   git rev-parse project03-m1d-r2-conditional-sealed
```

---

## 12. 剩余工作区状态

封板后预期：

- 已跟踪：B4A/B4B/B4C/B4D 文档、B4B 测试源码、Coordinator test-only hook、CMake 注册。
- 仍为未跟踪且不纳入封板：`.idea/`、`project03/tests/test_header_compile.cpp`。
- ignored：`project03/evidence-local/`、构建目录/产物。
- 未 commit/push 的额外文件：无（除上述未跟踪用户文件）。

条件性封板不改变此前提：**R2 内部恢复能力已证明的范围有限；R3 及真实交易恢复仍未授权。**
