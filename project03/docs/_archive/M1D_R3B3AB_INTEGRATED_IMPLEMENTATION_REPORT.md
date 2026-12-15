# M1D-R3B3A+B3B 合并实施报告

日期：2026-12-14（Asia/Tokyo）  
任务编号：`M1D-R3B3-IMPLEMENTATION-INTEGRATED`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：R3-B3A Funds/多合约补强 + R3-B3B CertificateCandidate 纯判定器。**未签发有效 RecoveryCertificate；未实现 R4 Gate/R5 CTP/发送撤单；未 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- R3-B3A 已补强完整 Funds（balance/available/margin/frozen、currency/scale、版本、缺失/零值区分）与多合约/账户级持仓覆盖；FakeSource 同步扩展。
- R3-B3B 已实现纯 CertificateCandidate 判定器、EvidenceFence/版本校验、失效与具体拒绝原因；始终不产生 Issued/Valid/ReadyPaused/DispatchEligible。
- R3 专项 29/29（R3B0 11 + B1/B2 10 + B3A/B3B 8）；相关专项 191/191；Debug/Release/ASan 全量均 **749/749 PASS**。
- 无 P0/P1。条件在于：真实生产受信身份/外部覆盖协议/真实 CTP 映射/真实 Audit/Loss/Latch 来源仍未建立；真实 R2 Marker 的 recovery/loss/latch 仍为 0；B3B 只支持合成 Candidate，不支持真实签发。

---

## 1. Git 基线

| 项 | 实测 |
|---|---|
| branch | `main` |
| HEAD | `8a79c889c20ed47366fbbe8631e6cb24696ead38` |
| R2 tag | `project03-m1d-r2-conditional-sealed` |
| tag 解析 | `8a79c889c20ed47366fbbe8631e6cb24696ead38` |
| origin/main | `104fb5e6c00234ef8901235a72896035804a2c77` |
| tracked 修改 | `project03/CMakeLists.txt` |
| 新增未跟踪 | B0/B1/B2/B3B 源码与测试、R3A/B0/B1B2/B3 文档、本报告、`.idea/`、`tests/test_header_compile.cpp` |
| R2 封板源码 | `core_replay.cpp`、`journal_coordinator.cpp` SHA256 未变 |

关键源码 SHA256：

```text
745345631C0FA0AE80FE05AC4D1628F60543C92B4D822C4E36A6C1823B913D33  project03/CMakeLists.txt
5233CCA202DE99C643EFE09B5C33D3C26B777466C934FC4F0177FFCF3F99D3CC  project03/include/p03/r3b0_recovery_evidence.hpp
5059173CA66FD3A03CBAF03C636376031E0B54D7F3EEBCAE4C051FF5B7D594BE  project03/src/r3b0_recovery_evidence.cpp
920C4AFD322F83C90CA5109C76177541A52D7FFE891C09CD76F84CA30A3404CE  project03/include/p03/r3_external_fact_reader.hpp
D2B6216EACAE68CE15A6783EE599142F32E65CF37652894B013CD4FAE364034A  project03/src/r3_external_fact_reader.cpp
EDD44A7726031A87588693C4CBCA4C45D7F0826B729606DA32BB22065027C70E  project03/include/p03/r3_reconciliation_engine.hpp
CF2477BF583A59A272611E86DB759CBF6901C6A36F09C479B96A8EF4DB6E924E  project03/src/r3_reconciliation_engine.cpp
9F679502A62BCF15C3881BE0BAB2AF4F4DB63B525CA4FF15136352F420C705DF  project03/include/p03/r3_certificate_candidate.hpp
012895E6AD6A403B52958A2C9A52A0B70B05E123558A0DB413D44DEBBC513570  project03/src/r3_certificate_candidate.cpp
B32DF2EF818D79A5B2E1D1122BE9C26F3D8E854627648C3C0E4210996B323B28  project03/tests/r3b3_certificate_candidate_tests.cpp
```

---

## 2. 修改文件清单

| 文件 | 改动 |
|---|---|
| `include/p03/r3b0_recovery_evidence.hpp/.cpp` | `FundsObservationFact` 增加字段存在标记 `has_balance/available/margin/frozen` 与 `currency_scale`；Observed 时缺字段返回 `MissingRequired`；scale>6 拒绝 |
| `include/p03/r3_external_fact_reader.hpp/.cpp` | funds 缺字段分类为 Partial；增加 fact.coverage 身份核对；观察序列/缺页/冲突继续 fail-closed |
| `include/p03/r3_reconciliation_engine.hpp/.cpp` | InternalFundsSnapshot 增加可选 balance/available/margin/frozen/currency/scale/version；InternalPositionSnapshot 增加 contract；snapshot 增加 positions/contracts；B2 实现全字段资金比较、多合约账户覆盖、空/缺/额外/冲突/冻结/在途/跨日检查；增加输入容器上限、OOM/异常 fail-closed wrapper |
| `include/p03/r3_certificate_candidate.hpp/.cpp` | 新增 CertificateCandidate 纯判定器、CertificateEvidenceFence、CertificateReason、失效/版本/TOCTOU 纯校验；始终 production_trust_available=false，不产生有效证书 |
| `tests/r3b0_fake_external_source.hpp` | 增加多合约 positions、Funds 缺字段场景 |
| `tests/r3b1b2_reconciliation_tests.cpp` | 适配完整 Funds 字段 |
| `tests/r3b3_certificate_candidate_tests.cpp` | 新增 B3A/B3B 专项与 R2→B1→B2→B3B 集成测试 |
| `CMakeLists.txt` | 最小注册 B3B 源码与测试 |

未修改生产 CoreLoop/OMS/Risk/Funds/Position、V1.1/ADR。

---

## 3. Funds 完整对账实现

- `FundsObservationFact` 字段：account/environment/broker、day、position_epoch、currency、currency_scale、has_* 标记、balance/available/margin/frozen、source/session/coverage/observation_version。
- 缺失与零严格区分：`has_*` 为 false 时 B0 返回 `MissingRequired`；B1 标记 Partial；B2/B3B 返回 NeedsReview/FundsIncomplete；零值在字段存在时合法。
- 查询失败与余额为零区分：`presence=QueryFailed` 强制 query_error 且金额必须为 0；`NotQueried` 独立；`Observed` 必须有字段与 coverage。
- B2 要求内部与外部 `balance/available/margin/frozen` 逐项相等，currency/scale 一致，position_epoch 一致，observation_version 与内部 funds_version 一致；任意缺失/差异 → NeedsReview/FundsIncomplete。
- 金额为整数 Money，无浮点容差；负值/超 max_money 拒绝；margin+frozen 求和检查 overflow（受 max_money 约束）；字段冲突保留原因。
- 不再只比较 available；FundsView local_ok/external_ok/uncovered 同时校验。

---

## 4. 多合约与账户级覆盖实现

- `ReconciliationInternalSnapshot` 支持 `contracts` 与 `positions[]`；`InternalPositionSnapshot` 带 contract。
- B2 覆盖面检查：所有内部 contract 必须出现在 coverage instruments；缺少任一 → NeedsReview；额外外部 contract 不自动纳入。
- 持仓按 contract 映射：每个内部合约必须有 Observed 外部四桶；外部额外合约/重复观察 → NeedsReview/Conflict；booked/frozen 逐桶比较；in_transit 非零 → NeedsReview；account/day 不一致 → Failed。
- 多合约测试覆盖：全部一致、缺少合约、额外合约、四桶冲突、frozen 冲突、in-transit、跨交易日、跨账户混用、contract universe fence 变化。
- B1 的合成覆盖仍只支持合成范围；不是生产账户级覆盖证明。

---

## 5. CertificateCandidate 判定器实现

- 复用 B0 `CertificateCandidateStatus`（NotIssuable/Incomplete/NeedsReview/Failed）、`CertificateValidationIssue` 语义；新增 `CertificateCandidateEvaluation` + `CertificateReason` 具体原因列表；不建立第二套状态。
- 输入：`ReconciliationRequest`、`ReconciliationResult`、candidate/current `CertificateEvidenceFence`、provenance、synthetic flag、current_time。
- 门禁检查：R2 Complete/decisions/digest、identity validity/provenance、B1 FactsValidated/query_completed/all coverage、coverage acceptance、UnknownSend、AuditIncomplete、LossGeneration、Kill/Latch、Funds 全字段/version、多合约 positions、外部事实 B0 再验证、fence/version。
- 输出：`candidate_structurally_valid` 仅在无阻断/无缺失/无冲突/无失效时为 true；合成完整证据返回 `NotIssuable` + `candidate_structurally_valid=true`，同时记录 `SyntheticEvidence` 与 `ProductionTrustUnavailable`。
- 没有 Issued/Valid/ReadyPaused/DispatchEligible 字段；`certificate_evaluation_issuable()` 恒 false。
- `evaluate` 捕获 OOM/异常返回 Failed，不返回部分成功 Candidate；error reasons 上限 64。

---

## 6. EvidenceVersion / Fence / 失效

`CertificateEvidenceFence` 包含：JournalId/WriterEpoch、RunId、account、day、contracts、RecoveryEpoch、LossGeneration、LatchVersion、last_event/core/ingress、coverage/observation version、profile、source session、valid_until。

`evaluate` 与 current_fence 逐项比较，区分：

- JournalChanged；
- AccountChanged / TradingDayChanged / ContractUniverseChanged；
- RecoveryEpochChanged / LossGenerationChanged / LatchVersionChanged；
- NewEconomicFact（last_event/core/ingress 前进）；
- QueryCoverageExpired（coverage/observation/profile/source session 变化或查询未完成）；
- Expired（current_time > valid_until）；
- EvidenceVersionMismatch / MissingEvidence / Conflict / IdentityMismatch；
- SyntheticEvidence / ProductionTrustUnavailable。

Candidate 不是永久有效：当前 fence 与 candidate fence 不匹配即 `NeedsReview`、`candidate_structurally_valid=false`，旧 Candidate 不可沿用。

---

## 7. TOCTOU 边界

本轮只做纯判定与调用方提供的 fence 比对：

- 不自动刷新有效证书；
- 不自动发送许可；
- 不自动清 Kill/Latch/AuditIncomplete/LossGeneration；
- 不恢复 OMS 发送、不打开 DispatchGate；
- 未来 R4 必须在发送前重新检查当前 fence、证书有效性、loss/latch/recovery 与门闩。
- 若外部查询与 Candidate/未来发送之间存在新事实/版本变化，Candidate 必须失效/重查；不得把一次 Reconciled 当永久有效。

---

## 8. Synthetic 与 ProductionTrust 隔离

- `synthetic_evidence=true` 不会被任何路径改为 false。
- `production_trust_available` 恒 false；`TrustedExternal` provenance 也没有 verifier，仍 `NotIssuable` + `ProductionTrustUnavailable`。
- 完整 FakeSource 只能得到 `CandidateStructurallyValid`（NotIssuable），不能得到有效证书。
- R2 ReplayResult、QueryCompleted、Reconciled、结构合法均不能单独签发证书。
- 无 `ReadyPaused`/`DispatchEligible`/授权 token。

---

## 9. 专项与集成测试

R3-B3 专项 **8/8 PASS**：

- `R3B3_funds_full_fields_and_versions`
- `R3B3_multi_contract_account_level_coverage`
- `R3B3_candidate_synthetic_never_issuable`
- `R3B3_r2_partial_failed_unknown_audit_kill`
- `R3B3_coverage_identity_and_generation_fail_closed`
- `R3B3_evidence_versions_expiry_and_invalidation`
- `R3B3_resource_limit_reasons_capped_and_no_issuance`
- `R3B3_integration_real_r2_to_candidate_not_issuable`

覆盖要点：

- Funds 完整/缺 balance/margin/frozen/available 冲突/account/currency/scale/版本/负值/上限。
- 多合约全部一致/缺合约/多合约/四桶/frozen/in-transit/跨日/跨账户/contract fence。
- Candidate 合成不可签发/ProductionTrustUnavailable/无 Ready/Dispatch。
- R2 Partial/Failed、UnknownSend、Audit、Kill/Latch、LossGeneration、QueryCoverage、Funds、多合约、错身份。
- EvidenceVersion 改变、TradingDay、新经济事实、Expired、旧 Candidate 失效。
- 输入 issue 100 条时 reasons 上限 64，仍 NeedsReview、不可签发。
- 真实 `JournalCoordinator` + `replay_journal_file` → `make_internal_snapshot` → B1 → B2 → B3B 集成，结果不 Reconciled、Candidate 不可签发。

R3 相关专项 **191/191 PASS**；B0/B1/B2 既有 21/21 保持通过。

---

## 10. Debug/Release/ASan

| 配置 | 结果 |
|---|---|
| Debug | **749/749 PASS**，exit 0；聚合 747 cases / 0 failed / 99,471 assertions |
| Release | **749/749 PASS**，exit 0；747 / 0 / 99,479 |
| MSVC ASan | **749/749 PASS**，exit 0；747 / 0 / 99,467；stderr 0；无 ASan marker |

- `/W4 /WX`：三配置 warning C=0、error C=0、error LNK=0。
- ASan：`/fsanitize=address /Zi`、`/INCREMENTAL:NO`、`ASAN_OPTIONS=abort_on_error=1`。
- TSan 未执行（MSVC 不提供；环境无 clang/g++/WSL）。
- 证据：`project03/evidence-local/r3b3ab/20261214_{debug,release,asan}/` 与 `20261214/`。

---

## 11. P0/P1/P2/P3

### P0

无。无发送/撤单/CTP/证书签发/Gate；Candidate 不可签发。

### P1

未发现。Funds 缺字段不通过对账；多合约缺失/额外/冲突 fail-closed；UnknownSend/Audit/Kill/Latch/Generation 不自动清除；Candidate 版本不匹配即失效；synthetic 不升级为 production trust。

### P2

1. 真实受信身份/外部覆盖协议/真实 CTP 映射仍不存在；B3B 仅合成 Candidate。
2. 真实 R2 Marker recovery/loss/latch 仍为 0；真实 R2 snapshot 缺少完整 Funds 字段，真实链路不能 Reconciled/签发。
3. B3A 多合约/完整 Funds 依赖 R3 内部快照扩展；未修改生产 Funds/Position/CoreLoop。
4. 真实 UnknownSend 可信解决/AuditIncomplete 持久化/LossGeneration 来源未建立。
5. 无真实掉电/TSan/Soak/SLA。
6. 无 RecoveryCertificate 签发、签名/受控存储、R4 Gate/真实 CTP。

### P3

1. B0 `FundsObservationFact` 新增 presence 标记/scale；默认 true/2 保持向后兼容。
2. 多合约内部 positions 需调用方提供；`make_internal_snapshot` 仍从单合约 CoreLoop 投影一个 position。
3. `valid_until` 使用 LogicalTime，由调用方提供；无墙钟。
4. B3B 复用 B0 status/issue，但 B0 既有 `evaluate_certificate_candidate` 仍保留为结构基础函数；B3B evaluator 增加 Reconcile/fence 层，无第二状态枚举。
5. OOM 采用 wrapper catch fail-closed；未用自定义 allocator 注入真实 bad_alloc，资源上限/原因上限已测试。
6. 证据 reasons 上限 64，可能截断超过 64 的细项。

---

## 12. 尚未具备的生产能力

- 真实受信运行身份、生产级外部覆盖与原子快照/水位。
- 真实 CTP TraderAPI/MdAPI 查询/回报/登录/结算。
- 真实订单/成交/持仓/资金外部映射与 UnknownSend 可信解决。
- 生产 AuditIncomplete/LossGeneration/Latch 来源与持久化。
- 有效 RecoveryCertificate 签发、签名、失效控制与 ReadyPaused。
- JournaledDispatchGate、真实发送/撤单。
- 掉电/TSan/Soak/生产 SLA。

---

## 13. 是否具备 R3-B3C 条件

**设计/集成准备条件：具备。真实生产集成条件：部分具备。**

- 可进入 R3-B3C：定义/接入真实受信身份与外部查询接口契约，前提是保持 Candidate 纯判定、无签发/发送。
- 不可直接进入生产签发：必须先解决真实身份、外部覆盖、完整 Funds/多合约生产映射、UnknownSend/Audit/Loss/Latch 真实来源，并获得独立签发授权。
- R4/R5 仍由独立授权，B3C 不得打开 Gate 或接入真实 CTP 发送。

---

## 14. 最终判定

**CONDITIONAL PASS。**

R3-B3A/B3B 实现、验证与集成链路已完成，三配置全量通过；无 P0/P1。条件为生产信任/真实外部覆盖/真实 Funds 多合约来源/UnknownSend/Audit/Generation 尚未建立；Candidate 仅可结构合法且不可签发。完成本轮后暂停，不进入 R3-B3C/B3D、R4 或 R5；未 commit/push/reset/clean。
