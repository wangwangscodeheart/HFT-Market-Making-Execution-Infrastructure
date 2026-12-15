# M1D-R3B3C+B3D 外部证据集成与 R3 收口报告

日期：2026-12-14（Asia/Tokyo）  
任务编号：`M1D-R3B3CD-EXTERNAL-EVIDENCE-INTEGRATION`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：R3-B3C 受信身份/外部证据来源集成 + R3-B3D 集成验证与 R3 收口。**未签发有效 RecoveryCertificate；未实现 R4 DispatchGate/R5 真实 CTP 发送；未 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- R3 算法与模拟环境闭环完成：R2 内部快照 → 独立预期身份来源 → B1 读取 → 覆盖一致性 → UnknownSend 解决 → B2 对账 → B3B Candidate → EvidenceFence 失效，已打通并验证。
- 生产受信身份、真实 CTP SDK/只读适配、生产覆盖协议、有效证书签发仍被阻断；没有伪造生产信任或 CTP 实现。
- R3 专项 36/36；相关专项 198/198；Debug/Release/ASan 全量均 **756/756 PASS**；无 P0/P1。
- 建议 R3 条件性封板：算法/模拟闭环封板，生产外部证据/证书/R4 门禁不封板。

---

## 1. 实际修改范围

| 文件 | 改动 |
|---|---|
| `include/p03/r3b0_recovery_evidence.hpp/.cpp` | `IdentityProvenance` 增加 `ExternalConfigUnverified`（仍非生产信任）；其余 B0 类型保持 |
| `include/p03/r3_certificate_candidate.hpp/.cpp` | Candidate 请求增加 `coverage_consistency`、`unknown_send_resolutions`；增加 `ExternalConfigUnverified` provenance；B3B 检查覆盖一致性与 UnknownSend 解决证据；仍无 Issued/Valid/Ready/Dispatch |
| `include/p03/r3_external_evidence.hpp` | 新增：预期身份文件加载/隔离、外部源能力契约、查询覆盖一致性/Fence、UnknownSend 解决、Generation/Audit 来源契约 |
| `src/r3_external_evidence.cpp` | 上述纯实现；无网络/CTP/线程/发送 |
| `include/p03/r3_integration.hpp` | 新增 R3 集成请求/结果与 `run_r3_integration` |
| `src/r3_integration.cpp` | 串联独立身份校验、B1 读取、覆盖一致性、UnknownSend 解析、B2 对账、B3B Candidate |
| `tests/r3b3_certificate_candidate_tests.cpp` | 为 Candidate 请求补充覆盖一致性 |
| `tests/r3b3cd_integration_tests.cpp` | 新增 7 个 B3C/B3D 专项与真实 R2 集成测试 |
| `CMakeLists.txt` | 最小注册新源与测试 |

未修改 R2 已有 Journal 格式/CoreLoop/OMS/Risk/Funds/Position、V1.1/ADR。

关键源码 SHA256：

```text
6D37F9D068F78FB53CD5922DAAC3741E8D018E4828D2B89E91A10303AAADDD06  project03/CMakeLists.txt
A4EC02E487FB8E5521073C387C5ED050541B81156AB2EF4BC49429149C01C466  project03/include/p03/r3b0_recovery_evidence.hpp
70E524E828DCC3415AE45544834586D28B5D20CF38687078189B37480F6E0F35  project03/src/r3b0_recovery_evidence.cpp
3F4D7270C305544531DA8FEFDABC57B8CC8B561CBE38ABABEA7D005E3768E2B8  project03/include/p03/r3_certificate_candidate.hpp
C36395387E52F79B4048D24A640EA2322F81C1DCBEA602B78319F3F017357BE6  project03/src/r3_certificate_candidate.cpp
ECBED12A94397190587A5D1CBD01E7F8DEDFEA6321077B720781B6F1A8FC2588  project03/include/p03/r3_external_evidence.hpp
19F5438B00480EB481F9C33746344ED76E55BC914AC7CF4F8979552186B271DE  project03/src/r3_external_evidence.cpp
EC05028CCF2F94458B7C5D9C3B70183A6EACA3EB8A2BA45DC22D6BFAB8756266  project03/include/p03/r3_integration.hpp
D7F86FE4DB2B1226890A761764A1BD9CA5D9F487AB7AA7B99466C892AE342B3B  project03/src/r3_integration.cpp
8201CADC8EEC5D158E7E72592EDB06901FBDCE97454DE76D16FEDBC074E33029  project03/tests/r3b3cd_integration_tests.cpp
```

---

## 2. 真实 SDK 与外部接口可用情况

实际检查：

- 仓库内无 `ThostFtdc*`、`TraderAPI`/`MdAPI` 头文件、库文件、CTP SDK 文档或交易/行情连接实现。
- 常见路径（`C:\ctp`、Program Files、用户目录）未发现 CTP SDK。
- 当前工程仅存在 `CtpConnect`/`ReconcileExternal` = Blocked、`FutureOperation` 列举和注释级 CTP 边界；无真实 CTP 代码。
- `ctp_sdk_available()` 实测返回 false；`ctp_read_only_capabilities()` 为 `sdk_available=false, capabilities_known=false, production_trusted=false`。
- `validate_external_source_contract` 对 CTP 返回 `SdkUnavailable`，对 Fake 返回 `ValidForSyntheticTest`，且 `production_trust_available=false`。
- 未创建伪造 CTP 实现；只实现 vendor-neutral 只读源能力/响应契约。

结论：真实只读 CTP 适配本轮未编译/未验证，缺 SDK/头文件/库/接口资料/测试环境。后续授权后以供应商实际字段和接口语义实现，不得凭空假设字段。

---

## 3. 受信身份来源

实现 `ExpectedIdentityRecord` + `load_expected_identity_file` + `identity_source_isolation_ok` + `validate_observed_identity_against_source`：

- 字段绑定：JournalId、WriterEpoch、RunId、InstanceId、TradingDay、Account/Environment/Broker、CoreConfig id/crc/profile、ContractUniverse、RecoveryEpoch、LossGeneration、LatchVersion、source/session/session_epoch、source_id/source_version。
- 来源隔离：预期身份文件路径必须不同于 Journal 路径；相同路径返回 `SourceIsolationViolation`，避免 Journal 自述自证循环。
- 文件加载有界（64 KiB、128 行、字段上限）；拒绝重复字段、非法/负值/溢出、缺失字段、不支持 schema、ContractUniverse 不含主合约。
- `production_trust_claim=1` 直接拒绝（`ProductionTrustClaimRejected`）；不允许调用者声明生产信任。
- 加载成功时 provenance 固定为 `ExternalConfigUnverified`，`production_trust_available=false`，并记录 `ProductionTrustUnavailable`；观察身份与预期不一致返回 IdentityMismatch。
- 该机制是受控加载/隔离，不是密码学认证；真实生产受信来源仍不存在。

---

## 4. 外部只读适配与 CTP 准备

- 复用 B1 `ExternalFactQuery`/`ExternalFactResponse`，新增 `ExternalSourceCapabilities`：
  - kind/vendor/profile/sdk_version、sdk_available、capabilities_known；
  - order/trade/position/funds 查询支持；
  - atomic_snapshot、lossless_tail、verified_watermark、external_quiescence 支持；
  - production_trusted 恒不接受 true。
- Fake 能力声明仅合成测试：`ValidForSyntheticTest`，不是生产来源。
- CTP 能力缺 SDK：`SdkUnavailable`；即使未来 SDK 存在，没有受信证明时仍 `ProductionTrustUnavailable`。
- 无真实网络、无 CTP TraderAPI/MdAPI、无登录/账户连接、无发送/撤单。

---

## 5. 查询覆盖及一致性协议

`ExternalQueryFrame` / `CoverageFence` / `assess_coverage_consistency`：

- 每帧绑定 QueryId/kind、source/session/session_epoch、recovery/loss、account/day、contracts、profile、request/response sequence、observation_version、query end、boundary method、live_report_sequence、session_changed/disconnected。
- 要求所有帧共享同一 account/day/contracts/source/session/epoch/recovery/loss/profile/boundary/live fence；响应序列严格递增且唯一（按 query instance + response sequence）。
- 断线/session changed → SessionChanged；任查询 Failed → QueryFailed；Incomplete → Partial；boundary Unknown 或能力不支持对应边界方法 → CoverageUnknown；混用账户/交易日/合约/边界/会话 → Conflict。
- 只有窗口、能力、序列全部一致才 `ConsistentForDeclaredScope`；仍 `production_trust_available=false`，Fake 标记 synthetic。
- 不使用固定 sleep/网络延迟假设；不把多个独立成功查询自动拼接成原子快照。
- CTP 能力缺失时 coverage consistency 为 CoverageUnknown/NeedsReview。

---

## 6. Audit / Loss / Latch 来源

实际审计：

- R2 `JournalCoordinator` Marker 当前固定写 `recovery_epoch=0, loss_generation=0, latch_version=0`；没有生产生成器/单调分配器。
- R2 `CoreLoop`/`LocalGate` 的 `RuntimeFaultState` 在本地故障时可含非零 latch/loss；Marker 不在生产路径携带这些代次。
- R2 Replay 对 Marker 非零 recovery/loss/latch 已按外部 latch 不确定性处理；0 是当前协议的唯一值，代表 R2 未携带生产 recovery generation，不是 B0 可用的有效 RecoveryEpoch。
- 没有生产 `AuditIncomplete` 类型/持久化生产者；B0/B2 仅消费输入事实。
- 新增 `GenerationSourceRecord`/`validate_generation_source`：recovery=0 为 `Uninitialized`；recovery>0 为 `ValidUnverified` 且 `production_trust_available=false`；`marker_generation_matches` 对 marker 0 与期望非零不匹配。
- 新增 `AuditSourceRecord`/`validate_audit_source`：验证 B0 Audit 形状，production trust 恒 false。
- 未修改封板 R2 持久化协议或生产 CoreLoop，未把 Marker 0 替换成非零常量。

---

## 7. UnknownSend 处理

`resolve_unknown_send(UnknownSendFact, ExternalFactReadResult, CoverageConsistencyResult)`：

- 只有覆盖一致性 `ConsistentForDeclaredScope` 才允许解决；否则 Unresolved。
- 匹配外部订单使用 local OrderId 或完整 ExternalOrderIdentity + SourceSession；多个匹配 → Conflict。
- 外部 Working/PartiallyFilled/Filled/Canceled → ResolvedAccepted；Rejected → ResolvedRejected；Unknown/无匹配且无法证明 → Unresolved。
- 撤单：external cancel Succeeded → ResolvedAccepted；Rejected → ResolvedRejected；None/Requested/Unknown → Unresolved。
- 外部不存在**不等于**未发送：只有 `journal_prefix_confirmed && !may_have_been_sent` 且覆盖一致才 `ProvenNotSent`；否则 Unresolved。
- `retry_permitted` 恒 false；未知发送/未知撤单不自动重试/补发。
- B3B Candidate 检查解析结果：任意 Unresolved/Conflict → NeedsReview/Failed；仅 resolved 证据可移除未决阻断，但 Candidate 仍不可签发。

---

## 8. 完整 R3 集成链路

`run_r3_integration`：

1. 独立预期身份（若有）校验 + 来源隔离/生产信任检查。
2. B1 `ExternalFactReader` 读取外部响应；构造查询帧。
3. `assess_coverage_consistency` 覆盖一致性/Fence。
4. 解析全部 UnknownSend；已解决移除未决阻断，未解决继续阻断。
5. 覆盖 acceptance 必须与一致性同时成立；B2 `Reconcile` 执行 Funds/多合约/OMS/成交/持仓/Audit/Kill/Latch 对账。
6. B3B `evaluate_certificate_candidate_evidence` 合并覆盖一致性、UnknownSend 解析证据、EvidenceFence/版本/失效判断。
7. 输出 Candidate；生产信任恒 false；无 ReadyPaused/DispatchEligible/发送能力。

集成验证：

- 合成完整链路：外部源 Fake、预期身份文件未验证、覆盖一致 → B2 Reconciled，Candidate `NotIssuable + candidate_structurally_valid=true`，`synthetic_evidence=true`，`production_trust_available=false`。
- 已解决 UnknownSend：解析为 ResolvedAccepted，B2 Reconciled，Candidate 结构合法但仍 NotIssuable。
- 未解决 UnknownSend：NeedsReview，Candidate 不结构合法。
- 预期身份不匹配/声明生产信任：Candidate Failed/不可签发。
- CTP 能力缺失：source contract SdkUnavailable，覆盖不一致，Candidate NeedsReview/不可签发。
- 真实 R2 全链路：JournalCoordinator + replay → integration → Candidate 不可签发。

---

## 9. 专项及三配置全量结果

R3-B3CD 专项 **7/7 PASS**：

- `R3B3CD_expected_identity_file_source_isolation_and_trust`
- `R3B3CD_ctp_sdk_and_source_contract`
- `R3B3CD_coverage_consistency_fence`
- `R3B3CD_unknown_send_resolution_contract`
- `R3B3CD_generation_and_audit_sources`
- `R3B3CD_full_integration_chain_synthetic_not_issuable`
- `R3B3CD_integration_real_r2_not_issuable`

R3 全部专项 **36/36 PASS**（B0 11 + B1/B2 10 + B3 8 + B3CD 7）；相关专项 **198/198 PASS**。

| 配置 | 结果 |
|---|---|
| Debug | **756/756 PASS**，exit 0；聚合 754/0/99,579 |
| Release | **756/756 PASS**，exit 0；754/0/99,593 |
| MSVC ASan | **756/756 PASS**，exit 0；754/0/99,579；stderr 0；无 ASan marker |

- `/W4 /WX`：三配置 warning C=0、error C=0、error LNK=0。
- ASan：`/fsanitize=address /Zi`、`/INCREMENTAL:NO`、`ASAN_OPTIONS=abort_on_error=1`。
- TSan 未执行（MSVC 不提供；环境无 clang/g++/WSL）。
- 证据：`project03/evidence-local/r3b3cd/20261214_{debug,release,asan}/` 与 `20261214/`。

---

## 10. P0/P1/P2/P3

### P0

无。无有效证书/Gate/发送/CTP；Candidate 不可签发；预期身份文件不可声明生产信任。

### P1

未发现。身份来源隔离、生产信任声明拒绝、覆盖一致性、UnknownSend 不自动重试、R2 失败/部分不签发、Fake 不升级生产信任、EvidenceFence 失效均 fail-closed。

### P2

1. 无真实 CTP SDK/只读适配；真实外部查询/回报/历史/水位/空结果语义未验证。
2. 生产受信身份仍未建立；文件加载器是未验证配置来源，无签名/硬件/OS 认证。
3. R2 Marker recovery/loss/latch 固定 0；无生产 generation/Audit 来源；真实 R2 不能获得生产 Candidate。
4. 生产外部覆盖协议/原子快照/水位未建立；Fake 仅合成声明范围。
5. 无有效 RecoveryCertificate 签发、签名/受控存储、撤销；R4 未实现。
6. 无 TSan、真实掉电、Soak/SLA。
7. OOM 使用 catch fail-closed，未做自定义 allocator 注入；容量/原因上限已验证。

### P3

1. 预期身份文件为 key=value 未验证格式，仅用于受控加载/隔离测试，不能作为生产认证。
2. CoverageFence 完整依赖供应商实际能力；CTP 能力字段缺失时只能 CoverageUnknown。
3. `ProvenNotSent` 仅限 local durable + !may_have_been_sent + 一致覆盖；证据不足保持 Unresolved。
4. R4 证据接口仅以 R3 输出约束形式整理，无生产 Gate/发送线程。
5. 真实 R2 集成测试因 generation 0 不可签发，符合封板边界。

---

## 11. R3 收口判定

| 项 | 判定 |
|---|---|
| A. R3 算法与模拟环境闭环 | **已完成**：R2 snapshot、身份来源隔离、B1、覆盖一致性、UnknownSend、B2、B3B、Fence 失效全链路打通 |
| B. 真实只读外部适配 | **未完成/缺 SDK**：仓库与环境无 CTP SDK；已实现 vendor-neutral 只读契约，CTP 保持 SdkUnavailable |
| C. 生产受信身份 | **未具备**：仅 ExternalConfigUnverified 加载/隔离，production trust 恒 false |
| D. 外部覆盖充分证据 | **未具备**：仅合成/声明范围；CTP 能力与真实覆盖协议缺失 |
| E. 有效 RecoveryCertificate | **仍被阻断**：无签发/签名/生产信任/完整外部证据 |
| F. R4 独立开发/模拟集成条件 | **条件性具备**：Candidate/EvidenceFence/未知发送/失效输出可作为 R4 输入约束；R4 必须独立实现最终发送前重验，不能把 Candidate 当授权 |

建议：**R3 条件性封板（算法/模拟闭环）**。真实 CTP/生产身份/真实覆盖/有效证书/R4 Gate 不封板，继续登记生产阻断。

---

## 12. R4 实施前置条件

R4 将来消费 R3 输出时必须：

1. 只接受 Candidate + EvidenceFence + 当前事实重验；Candidate 不等于有效 Certificate。
2. 检查 RecoveryEpoch/LossGeneration/LatchVersion、Kill 状态、证据版本/撤销、查询覆盖。
3. 在发送前重新验证当前 fence；任何新成交/订单/未知发送/Audit/Generation 变化 → 拒绝发送/重新对账。
4. 不自动清除 Kill/Latch/AuditIncomplete、不回退 LossGeneration、不自动重试 UnknownSend。
5. 有效 RecoveryCertificate 必须独立授权签发/验证；R4 不得从 synthetic/Reconciled/Candidate 推导授权。
6. 真实 CTP 发送属 R5 独立授权；R4 不得默认接入真实交易接口。

---

## 13. 剩余生产阻断项

- 真实 CTP SDK/头文件/库/接口文档/测试环境缺失；只读适配未编译验证。
- 生产受信身份与密码学/受控存储认证缺失。
- R2 Marker recovery/loss/latch 生产来源与 AuditIncomplete 持久化缺失。
- 真实外部历史/成交量/持仓/资金覆盖、断线/重连/迟到回报协议未验证。
- 有效 RecoveryCertificate、R4 DispatchGate、R5 真实 CTP 发送均未实现且未授权。

---

## 14. 最终判定

**CONDITIONAL PASS。**

R3 算法与模拟集成闭环完成，新增专项与三配置全量通过；无 P0/P1。真实 CTP SDK/只读适配、生产受信身份、真实覆盖协议、有效 RecoveryCertificate 仍阻断；R4 仅具备独立开发/模拟集成的前置接口条件。完成本轮后暂停，不进入 R4/R5 正式实施；未 commit/push/reset/clean。
