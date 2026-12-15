# M1D-R3B0 外部恢复事实、受信身份契约与 FakeSource 基础设施报告

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R3B0-RECOVERY-EVIDENCE-FOUNDATION`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：R3-B0 基础类型、严格验证与测试 FakeSource。**未实现完整对账状态机、RecoveryCertificate 签发、R4 DispatchGate、真实 CTP 或发送能力；未 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：PASS（仅代表 R3-B0 事实基础设施完成）。**

- 新增受信身份（仅 A/B 来源）、QueryCoverage、OMS/成交/持仓/资金观察、UnknownSend、AuditIncomplete/LossGeneration、CertificateCandidate 基础类型与纯验证函数。
- 新增无网络/无 CTP/无线程/无发送能力的确定性 FakeSource，覆盖 15 类注入。
- R3-B0 专项 11/11 PASS；相关专项 127/127 PASS；Debug/Release/MSVC ASan 全量均为 **731/731 PASS**。
- 无 P0/P1；存在 P2/P3 限制，见 §11。
- 未实现、未宣称：真实受信身份、真实 CTP 查询、完整外部对账、有效 RecoveryCertificate、ReadyPaused、DispatchEligible、真实掉电/TSan/Soak。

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
| 新增未跟踪 | `include/p03/r3b0_recovery_evidence.hpp`、`src/r3b0_recovery_evidence.cpp`、`tests/r3b0_fake_external_source.hpp`、`tests/r3b0_recovery_evidence_tests.cpp`、本报告 |
| 既有未跟踪 | `.idea/`、`tests/test_header_compile.cpp`、R3A 契约文档 |
| R2 源码 | `core_replay.cpp`、`journal_scan.cpp`、`journal_worker.cpp`、`journal_coordinator.cpp` SHA256 与 R2 封板一致，未修改 |

---

## 2. 本轮修改清单

| 文件 | 类型 | 说明 |
|---|---|---|
| `include/p03/r3b0_recovery_evidence.hpp` | 新增 | 身份/覆盖/OMS/成交/持仓/资金/UnknownSend/Audit/CertificateCandidate 类型与验证声明 |
| `src/r3b0_recovery_evidence.cpp` | 新增 | 纯验证、比较、评估实现 |
| `tests/r3b0_fake_external_source.hpp` | 新增（测试） | 确定性 FakeSource，15 类注入 |
| `tests/r3b0_recovery_evidence_tests.cpp` | 新增（测试） | 11 个专项用例 |
| `CMakeLists.txt` | 修改 | 新增 `p03_recovery_evidence` 库并注册测试，最小改动 |
| 本报告 | 新增 | 实施与验证记录 |

未修改 `recovery_facts.hpp`、`dispatch_facts.hpp`、CoreLoop、OMS、Risk、Funds、Position、JournalFile/Writer/Worker、Scanner/Codec/Coordinator/Replay、V1.1/ADR。

关键源码 SHA256：

```text
C1AFAFBF021F3C4A74F6900B43CF15774AEF63EB6CF7DB5E32DC545B2015F3A8  project03/CMakeLists.txt
5F6C95F456A530775D169969E961BBD2FB6F7575F3508E5CC001C90A6F1BB1D2  project03/include/p03/r3b0_recovery_evidence.hpp
E89196E64348ACEBAD5073824481D544327476F0D7B30A9339454463F63BD238  project03/src/r3b0_recovery_evidence.cpp
46029B59AAC544D328219E149120395DB3DC26E184CCA78F5E1C6810C03B4330  project03/tests/r3b0_fake_external_source.hpp
AC2D9224B92AA39B25FCA6C46A049A4B93BC9B7C36C7CAF476251F9EACB51EF2  project03/tests/r3b0_recovery_evidence_tests.cpp
```

---

## 3. 与 R3A 正式契约的对应关系

| R3A 契约 | R3-B0 实现 |
|---|---|
| 受信身份基础（A/B/C 区分） | `RecoveryIdentityFact`、`validate_recovery_identity`、`validate_identity_against_expected`、`validate_identity_progress` |
| QueryCoverage | `QueryCoverageObservation` 包装既有 `QueryCoverageFact`；`assess_query_coverage`、`compare_coverage_boundaries` |
| OMS 外部观察 | `OrderObservationFact`、`classify_order_observation`、`compare_external_aliases` |
| 成交观察/去重 | `TradeObservationFact`、`validate_trade_observation`、`compare_trade_observations` |
| 四桶/资金观察 | `PositionObservationFact`、`FundsObservationFact`、presence/scope 验证 |
| UnknownSend | `UnknownSendFact`、`validate_unknown_send`；`unknown_send_retry_permitted()` 恒 false |
| AuditIncomplete/LossGeneration | `AuditIncompleteFact`、`AuditResolutionEvidence`、单调/清除验证 |
| CertificateCandidate | 非签发类型与 `evaluate_certificate_candidate`；无 Ready/Dispatch token |
| FakeSource | `tests/r3b0_fake_external_source.hpp`，15 类场景 |

---

## 4. 受信身份已有能力与缺口

### 4.1 已实现

- `IdentityProvenance` 明确区分 `JournalSelfReported`（A）、`HarnessExpected`（B）、`TrustedProduction`（C）。
- R3-B0 只接受 A/B；`TrustedProduction` 返回 `UntrustedSource`。
- `production_identity_trust_available()` 恒 false；即使身份结构完整，也不产生生产信任。
- 校验拒绝：
  - 缺失 Journal/Run/Instance/Day/Contract/Config/RecoveryEpoch/Account/Session；
  - `schema_version` 不支持；
  - expected/observed 身份不一致；
  - 跨交易日 `CrossDayMix`；
  - Epoch/Loss/Latch 回退 `EpochRegression`；
  - loss 增加但 latch 未增加 `NeedsReview`；
  - 非法 provenance。
- 固定 `WriterEpoch=1`、`RunId=1`、`recovery/loss/latch=0` 等测试常量没有被任何函数标记为受信。

### 4.2 尚未具备

- 真实生产受信身份来源（券商账户、CTP 会话、配置/交易日/合约权威注册表）。
- `WriterEpoch`/`RunId`/`RecoveryEpoch`/`LossGeneration`/`LatchVersion` 的持久化单调分配器。
- 密码学认证/签名；当前只有结构验证，不构成真实性证明。

---

## 5. QueryCoverage 结构与验证

### 5.1 结构

`QueryCoverageObservation` 复用 `QueryCoverageFact`：

- Account、RunId、QueryId、RecoveryEpoch、LossGeneration、SourceSessionIdentity；
- TradingDay 起止、Contract universe、Query kind（Orders/Trades/Positions/Funds）；
- OrderCoverage / trade identity scope；
- profile、CoverageBoundaryMethod、QueryEndStatus、expected/received pages、missing items、raw evidence refs；
- 新增：`ObservationMetadata`（source/profile/scope/currency/request_begin/response_end）、`EvidenceOrigin`、`observation_version`、`query_error`、`absence_semantics_proven`。

### 5.2 验证与评估

- `validate_query_coverage`：验证 shape、identity、scope、profile、metadata source/profile 一致性、时间窗口、origin、version；拒绝 `absence_semantics_proven=true`。
- `assess_query_coverage`：
  - `QueryFailed`：查询失败；
  - `Incomplete`：查询未结束或分页不足；
  - `CoverageUnknown`：boundary Unknown、missing items；
  - `QueryCompleted`：结构完整 + 查询正常结束 + 分页匹配；
  - `InvalidShape`：结构不合法。
- **`QueryCompleted` 仍不证明覆盖充分、边界一致或真实外部状态。** `query_coverage_is_sufficient()` 恒 false。
- `compare_coverage_boundaries` 只返回 `CompatibleIdentityOnly` 或明确 mismatch；不宣称原子快照。
- `validate_observation_scope_against_coverage` 检查 Account/Day/Contract 与覆盖一致。
- `validate_observation_sequence` 检查观察顺序：空=`NotQueried`、回退=`OutOfOrder`、重复=`Duplicate`。

---

## 6. OMS/Trade/Position/Funds 事实类型

### 6.1 OMS

`OrderObservationFact` 仅表达观察事实：

- 可选本地 OrderId、ClientOrderId、外部 `ExternalOrderIdentity`；
- account/day/contract/status/cumulative filled/remaining/original/cancel state/source session/sequence/time/coverage/version。
- `validate_order_observation` 检查必填、ID、枚举、数量边界、overflow、filled+remaining<=original、metadata、coverage account。
- `classify_order_observation` 返回 `Complete/RequestOnly/Unidentified/LocalOnly/Invalid`；不做自动别名绑定。
- `compare_external_aliases` 要求 exchange + OrderRef + FrontId + SessionId + OrderSysId + SourceSession 全匹配；同 OrderRef 不同 session 返回 `Mismatch`，缺项返回 `InsufficientIdentity`。

### 6.2 成交

`TradeObservationFact` 使用既有 `TradeKey`，并保留外部 order alias、side/offset/quantity/price/source/coverage/version。

- `validate_trade_observation` 检查 key/instrument/day/side/offset/qty/price/ID/来源/覆盖。
- `compare_trade_observations` 返回 `Distinct/Identical/Conflicting`。
- 同一经济键不同来源但内容相同 → `Identical`；同键异内容 → `Conflicting`；不同 trade_id → `Distinct`。
- 不修改 `ExecutionLedger`，不补账、不改仓位。

### 6.3 持仓/资金

`PositionObservationFact`：

- presence: `NotQueried/QueryFailed/Observed`；
- account/day/contract、四桶 booked/frozen/in_transit、source/coverage/version；
- 负量、超限、bucket 求和 overflow、account/coverage 不匹配均拒绝；
- `NotQueried` 与 `QueryFailed` 明确区分，零值不自动解释为已查询。

`FundsObservationFact`：

- presence、account/day/position_epoch/currency；
- balance/available/margin/frozen（整数 Money，无浮点）；
- 非负、上限、margin/frozen 与 balance 不一致返回 `NeedsReview`；
- `validate_position_funds_scope` 只验证 account/day/coverage 作用域，不把结构验证冒充经济对账。

---

## 7. UnknownSend 与 AuditIncomplete

### 7.1 UnknownSend

`UnknownSendFact` 包含：

- 本地 order/command/cancel/reservation/run/journal/acknowledged prefix；
- `may_have_been_sent`、`external_exists`、external alias、coverage、reason、state、manual flag、first_unknown_at/version。

规则：

- `unknown_send_retry_permitted()` 恒 false；不存在 retry 转换 API。
- `Open/Failed` 必须保留人工处理标记，否则 `NeedsReview`。
- `ResolvedPresent/Absent` 在 R3-B0 仍返回 `NeedsReview`：可以表达观察，但不能证明已解决。
- 外部确认缺失/覆盖缺失/冲突 → `NeedsReview/Conflict`。
- 不实现 `SendState` 的真实外部转移，不产生发送命令。

### 7.2 AuditIncomplete / LossGeneration

`AuditIncompleteFact` 包含 kind、run/journal/account/day/contracts、缺失 ingress 范围、source session、recovery/loss/latch、evidence refs、resolved_through、historical/manual。

- `validate_audit_incomplete`：active 时要求 recovery epoch、latch version、source session、时间范围；CallbackLoss 要求 loss>0 与 related unknown IDs；ExternalCoverageGap/Manual 要求证据 refs。
- `validate_audit_transition`：loss/latch/recovery 不得回退；resolved 不得回到 unresolved；active→inactive 必须有非空 coverage/certificate-candidate refs 与 resolved_through；空证据不能清除。
- `validate_audit_loss_relationship`：loss>0 但 inactive/unresolved → NeedsReview；active 要求 latch>0。
- 不接管生产 KillSwitch，不修改 CoreLoop 交易控制。

---

## 8. CertificateCandidate 非授权边界

`CertificateEvidenceSet` / `CertificateCandidate` 包含：

- identity、ReplayEvidenceSummary、coverage、orders/trades/positions/funds、unknown sends、audit、validated core/ingress、profile、raw refs；
- `CertificateCandidateStatus` 只有 `NotIssuable/Incomplete/NeedsReview/Failed`，**没有 Issued/Valid/Ready/DispatchEligible**。

`evaluate_certificate_candidate`：

- 校验 identity、Replay journal、Replay Complete、coverage、观察事实、UnknownSend、Audit、epochs；
- 无论 FakeSource 是否全部成功，都追加 `UntrustedSource`（无生产受信身份）；
- `certificate_candidate_issuable()` 恒 false；
- 不生成有效证书、不产生 ReadyPaused、不向 R4 提供 token。

---

## 9. FakeSource 设计与异常注入

`FakeExternalSource`：

- 无网络、无 CTP、无线程、无 `send/cancel` 方法、无随机 sleep、无全局单例；
- 返回固定数量的合成观察（4 个 coverage + 有限订单/成交/持仓/资金）；
- `synthetic_only=true`，`external_network_used=false`，`ctp_used=false`，`can_send_order=false`，`can_cancel_order=false`；
- 同样输入两次返回相同结构（确定性）。

15 类注入：

| 注入 | FakeSource 行为 | 验证结果 |
|---|---|---|
| 正常完整 | Complete + 完整数据 | QueryCompleted；结构通过 |
| 空响应 | Complete，无数据 | QueryCompleted；不证明不存在 |
| 查询失败 | Failed + InjectedFailure | QueryFailed |
| 部分响应 | Incomplete + missing page | Incomplete |
| 查询期间状态变化 | revision begin/end 不同、boundary Unknown | CoverageUnknown |
| 重复成交 | 同 TradeKey 同内容 | Identical |
| 冲突成交 | 同 TradeKey 异数量 | Conflicting |
| 未知订单 | 无 local OrderId、有 external | Unidentified/Complete 但不自动关联 |
| 未知发送 | UnknownSend Open | NeedsReview；retry=false |
| 账户不匹配 | 观察 account 错 | WrongIdentity |
| 交易日不匹配 | 观察 day 错 | WrongTradingDay |
| 覆盖不足 | boundary Unknown/missing | CoverageUnknown |
| 分页缺失 | expected=2/received=1 | Incomplete |
| 观察顺序冲突 | seq 2 后 1 | OutOfOrder |
| 资金/持仓不一致 | margin>balance | NeedsReview |

FakeSource 只用于结构/失败语义测试，不是生产信任源，不证明真实 CTP 或外部状态。

---

## 10. Debug/Release/ASan 验证

| 配置 | 实际命令 | 结果 |
|---|---|---|
| Debug | `cmake --build project03/build --config Debug`；`ctest --test-dir project03/build -C Debug --output-on-failure` | **731/731 PASS**，exit 0；聚合 729 cases / 0 failed / 99,262 assertions |
| Release | fresh `%TEMP%`：`cmake -S project03 -B <temp> -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release`；`cmake --build <temp> --config Release`；`ctest -C Release` | **731/731 PASS**，exit 0；729 / 0 / 99,260 |
| MSVC ASan | fresh `%TEMP%`，RelWithDebInfo，`-DCMAKE_CXX_FLAGS="/fsanitize=address /Zi"`、`-DCMAKE_EXE_LINKER_FLAGS="/INCREMENTAL:NO"`；`ASAN_OPTIONS=abort_on_error=1` | **731/731 PASS**，exit 0；729 / 0 / 99,250；stderr 0；无 ASan marker |

- `/W4 /WX`：三配置 `warning C`=0、`error C`=0、`error LNK`=0。
- R3-B0 专项：11/11 PASS。
- 相关专项（R3B0 + RECOVERY_FACTS + DISPATCH_FACTS + CORE_REPLAY + JOURNAL_COORDINATOR + R2B4B）：127/127 PASS。
- Debug/Release/ASan 全量均包含 R2B4B 20 个用例和 R3B0 11 个用例。
- TSan 未执行：MSVC 不提供；环境无 clang++/g++/clang-cl/WSL 发行版。未声称并发无竞态。
- 证据目录：`project03/evidence-local/r3b0/20261212_{debug,release,asan}/` 与 `20261212/`。

---

## 11. P0/P1/P2/P3

### P0

无。新增代码无发送/撤单/CTP/网络/线程；`UnknownSend` 无 retry API；CertificateCandidate 不可签发；DispatchGate 未实现。

### P1

未发现。重点边界：

- 身份不匹配/回退/跨日 → fail-closed；
- QueryCompleted 不被当作覆盖充分；
- 同 OrderRef 不同 session 不自动匹配；
- 同 TradeKey 异内容 → Conflicting；
- UnknownSend 不能转换重试；
- AuditIncomplete 空证据不能清除；
- CertificateCandidate 永远 NotIssuable/非授权。

### P2

1. 无真实受信身份来源；`TrustedProduction` 被拒绝但生产来源尚未建立。
2. FakeSource 成功不证明真实 CTP/外部状态；QueryCompleted 仍不是覆盖充足。
3. 未实现完整外部对账状态机/成交补账/仓位更新/资金锚点替换。
4. 未实现 RecoveryCertificate 签发、签名/受控存储、失效控制。
5. 未验证真实掉电、TSan、Soak、SLA。
6. `position/funds` 经济一致性只做基础范围/资金自洽，不做真实四桶经济对账。
7. `UnknownSend` ResolvedPresent/Absent 在 B0 仍 NeedsReview，尚不能证明已解决。

### P3

1. QueryCoverageAssessment 的 `NeedsReview` 值保留给后续阶段，当前主要由 `CoverageUnknown/Incomplete` 表达。
2. `CertificateCandidate` 的 issue 只做结构/语义检查，不验证真实签名。
3. BadAlloc 未注入；验证函数不分配大对象，主要覆盖容器/字符串上限。
4. FakeSource 的“资金/持仓不一致”是资金内部不一致，不是完整外部经济对账。
5. 观察事实只读，不进入 OMS/CoreLoop；R3-B2 才实现接入。
6. 没有运行时发送计数器；零发送由类型/API 结构证明。

---

## 12. 尚未实现的能力

- 真实受信运行身份、外部账户/会话/订单映射。
- 真实 CTP TraderAPI/MdAPI 查询/回报/登录/结算确认。
- 完整外部对账状态机、未知发送解决、成交补账、四桶/资金对账、跨日材料。
- RecoveryCertificate 签发/持久化/签名/失效、ReadyPaused。
- JournaledDispatchGate、真实发送/撤单、真实 CTP。
- 掉电/torn write、TSan、长期 Soak、生产 SLA。
- 完整 BadAlloc/资源耗尽注入。

---

## 13. 是否具备 R3-B1 实施前置条件

**是（仅限 FakeSource/契约层）。**

- 已具备：身份/覆盖/OMS/成交/持仓/资金/UnknownSend/Audit/CertificateCandidate 类型与验证；确定性 FakeSource；fail-closed 测试。
- R3-B1 可以在此基础上实现外部事实读取适配契约、覆盖测试和假数据源扩展。
- 仍不具备：真实 CTP 查询/回报、真实受信身份、生产覆盖协议、证书签发、R4 Gate。
- R3-B1 禁止：真实 CTP 接入、发送/撤单、证书签发、ReadyPaused/DispatchEligible、修改 R2 封板语义。

---

## 14. 最终判定

**PASS（R3-B0 only）。**

R3-B0 的事实基础设施、严格验证、非授权边界和确定性 FakeSource 已完成并通过三配置全量；无 P0/P1。该 PASS 不表示 R3 完整对账、RecoveryCertificate、DispatchGate、真实 CTP 或生产恢复已完成。本轮按授权暂停，不进入 R3-B1/B2/B3/B4，未 commit/push/reset/clean。
