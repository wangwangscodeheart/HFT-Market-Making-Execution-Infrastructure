# M1D-R3B3 RecoveryCertificate 证据门禁与候选判定设计

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R3B3-CERTIFICATE-EVIDENCE-GATE`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：证书证据门禁、真实前置缺口分析、CertificateCandidate 判定规则与下一阶段规划。**本轮不签发有效 RecoveryCertificate；不实现生产代码、R4 Gate 或 R5 CTP；不 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- R3-B1/B2 已能产生有边界、可解释、fail-closed 的合成对账结果；可作为 CertificateCandidate **判定逻辑**的输入。
- 但当前不能签发有效 RecoveryCertificate：真实受信身份、真实外部覆盖、完整 Funds/多合约映射、UnknownSend 可信解决、Audit/Loss/Latch 真实来源均未建立。
- 建议下一步只实施 **受限 CertificateCandidate 纯判定器**：允许 `CandidateStructurallyValid`（仅合成范围），但必须保持 `NotIssuable` / `production_trust_available=false`，不产生 ReadyPaused/DispatchEligible/发送 token。
- 有效证书签发必须等待真实外部证据和独立授权，不能由 ReplayResult、FakeSource、QueryCompleted 或 Reconciled 自动升级。

---

## 1. Git 基线与审查范围

| 项 | 实测 |
|---|---|
| branch | `main` |
| HEAD | `8a79c889c20ed47366fbbe8631e6cb24696ead38` |
| R2 tag | `project03-m1d-r2-conditional-sealed` |
| tag 解析 | `8a79c889c20ed47366fbbe8631e6cb24696ead38` |
| origin/main | `104fb5e6c00234ef8901235a72896035804a2c77` |
| tracked 修改 | `project03/CMakeLists.txt` |
| 未跟踪 | B0/B1/B2 源码与测试、R3A/B0/B1B2 文档、`.idea/`、`tests/test_header_compile.cpp` |
| 本轮新增 | 仅本设计报告 |

已审查：R3A 契约、B0 报告与 `r3b0_recovery_evidence.hpp/.cpp`、B1/B2 报告与源码、R2 条件性封板报告、`recovery_facts.hpp`、`dispatch_facts.hpp`、OMS/TradeKey/Position/Funds/Risk、R2 `ReplayResult`、V1.1/ADR001–010。

---

## 2. 当前 R3-B1/B2 到底能证明什么

| 能力 | 当前证明 | 不能证明 |
|---|---|---|
| B0 结构验证 | 字段/枚举/边界/身份/epoch/容器/单调性 | 真实外部事实、真实身份 |
| R2 内部快照 | Journal 已验证前缀、CoreState 只读投影 | Owner ACK、外部状态、物理掉电 |
| B1 读取 | 同步 FakeSource 响应的结构/覆盖状态/冲突/分页/顺序 | 真实 CTP 查询、真实覆盖、原子快照 |
| B2 对账 | 在显式合成 acceptance 下的订单/成交/持仓/资金/UnknownSend/Audit/Kill/Latch 判定 | 生产外部真实性、完整资金/多合约、有效证书 |
| Reconciled | 当前合成证据范围内一致 | 发送授权、ReadyPaused、Certificate、外部对账完成 |

B1/B2 的 `Reconciled` 已明确标记 `synthetic_evidence=true`、`production_trust_available=false`；`external_coverage_accepted` 是测试输入，不是生产覆盖证明。

---

## 3. 证据等级

| 等级 | 名称 | 能证明 | 不能证明 | 升级条件 |
|---|---|---|---|---|
| L0 | StructurallyValid | 字段合法、结构/边界/枚举/身份形状正确 | 任何真实性 | 通过 R1/R2 |
| L1 | JournalVerified | R1 扫描验证；R2 已验证内部前缀/Decision/Digest | 外部事实、ACK、掉电 | 外部读取 |
| L2 | SyntheticExternal | FakeSource 合成事实与算法/负向语义 | 真实外部状态/覆盖 | 替换为受信外部源 |
| L3 | QueryCompletedCoverageUnknown | 查询正常结束 | 覆盖充分、原子快照、外部一致 | 可信 coverage boundary/水位 |
| L4 | TrustedExternalCoverage | 来源受信、账户/会话/交易日/合约/覆盖充分 | 完整经济对账/证书 | 完成 B2 + Funds/多合约 |
| L5 | ReconciledDeclaredScope | 当前声明范围内各域一致 | 证书、发送资格、范围外事实 | Candidate 门禁 |
| L6 | CertificateCandidate | 证据完整、版本/失效/来源满足候选门禁 | **有效证书**、发送授权 | 独立签发授权 + R4 |
| L7 | IssuedCertificate | 受信证书（未来） | 未来状态/范围外事实/发送 | R4 gate 独立验证 |

禁止升级：

- L2 synthetic → L4/L7：必须更换为真实受信来源，不能改写 provenance。
- L3 QueryCompleted → L4/L5：必须有 coverage boundary/水位/覆盖证据。
- L5 Reconciled → L7：只能进入 L6 Candidate；不得自动签发。
- L6 Candidate → ReadyPaused/DispatchEligible：不存在该转换；R4 独立授权。
- CRC32/结构合法 → TrustedProduction：禁止。

---

## 4. RecoveryCertificate 门禁逐项

| 门禁 | 当前实现 | 生产可信来源 | FakeSource 可测 | 缺失阻断 | 硬前置 |
|---|---|---|---|---|---|
| R1 Journal 验证 | 已实现 | Journal 文件本身 | 可 | `Failed/JournalScan` | 是 |
| R2 已验证前缀/限制 | 已实现 | ReplayResult | 可 | `NeedsReview/Failed` | 是 |
| 独立受信运行身份 | 仅 A/B 形状 | **无** | 仅结构 | `UntrustedSource`/`WrongIdentity` | 是 |
| Account/TradingDay/Contract | 当前 config/anchor/fixture | **无独立来源** | 可 | `WrongIdentity/CrossDayMix` | 是 |
| External Query Coverage | B1 结构/合成 | **无真实覆盖协议** | 可 | `CoverageUnknown/NeedsReview` | 是 |
| OMS 外部委托映射 | B0 类型 + B2 合成 | **无真实 CTP 映射** | 可 | `NeedsReview` | 是 |
| UnknownSend 完整解决 | B0/B2 始终 NeedsReview | **无可信解决** | 可 | `NeedsReview` | 是 |
| 成交去重/补齐证据 | B0/B2 判断，不补账 | 无真实外部成交 | 可 | `NeedsReview/Conflict` | 是 |
| 四桶持仓一致 | B2 单合约合成 | 无多合约/真实外部 | 可 | `NeedsReview` | 是 |
| 完整 Funds 一致 | 仅 available/external budget | **无 balance/margin/frozen 本地映射** | 部分 | `NeedsReview` | 是 |
| AuditIncomplete | B0 类型/局部验证 | **无生产持久化/回报丢失源** | 可 | `NeedsReview` | 是 |
| LossGeneration | 类型/Marker 字段 | R2 Marker 仍为 0 | 可 | `EpochRegression` | 是 |
| Kill/Latch | B2 输入 | 无真实 Kill/外部 latch 源 | 可 | `NeedsReview/Failed` | 是 |
| 查询时点/覆盖边界 | B1 结构、B2 synthetic acceptance | **无生产原子快照/水位** | 可 | `CoverageUnknown` | 是 |
| Evidence provenance | B0 枚举/合成 | **无受信外部 provenance** | 可 | `UntrustedSource` | 是 |
| Candidate 版本/失效 | B0 Candidate 类型 | 未实现失效控制 | 可 | `Incomplete/NeedsReview` | 是 |

结论：除 R1/R2 外，**真实生产硬前置均未满足**；当前只能验证 Candidate 判定结构和负向 fail-closed。

---

## 5. R3-B1/B2 已知缺口与关闭方式

### 5.1 Funds 全字段

当前 B0 `FundsObservationFact` 有 balance/available/margin/frozen；B1 验证非负、上限、金额关系；B2 的 `InternalFundsSnapshot` 只有 external_available/FundsView，因此只比较 available/external budget，**未比较 balance/margin/frozen 与本地资源/覆盖**。

关闭条件：

1. 定义币种/最小单位/精度/profile；禁止浮点。
2. 内部 Funds 证据需包含 balance/margin/frozen 或可证明的映射到 FundResource/CoverageProof。
3. 明确 missing/zero/not queried/failed 四态；零值不得代表缺失。
4. 外部 funds 查询覆盖必须覆盖 account/currency/position epoch；部分覆盖 → NeedsReview。
5. 资金字段不一致 → NeedsReview/Failed；不得只凭 available 一致签发 Candidate。

### 5.2 多合约/持仓

当前 CoreLoop/R2 单合约；B2 对额外 external contract 只返回 NeedsReview。

关闭条件：

1. Account-level contract universe 明确；每个合约独立四桶/frozen/in-transit。
2. 外部 cover 必须覆盖整个 universe 或显式声明部分范围；部分覆盖不得证明整个账户。
3. 不同合约身份冲突、缺失合约、空结果与未查询必须区分。
4. 跨 TradingDay/今昨规则/换月必须显式处理。
5. 完整账户 Candidate 必须要求 universe 全量覆盖；单合约匹配只能 CandidateStructurallyValid for scope。

### 5.3 UnknownSend

当前 B2 对任何 UnknownSend（含 B0 Resolved）均 NeedsReview；没有可信解决。

关闭条件：

1. 外部查询覆盖包含 account/session/day 的全部 orders/trades，且有可证明的全覆盖边界。
2. 本地意图/OrderRef/FrontId/SessionId/OrderSysId/ClientOrderId 完整绑定；同名 OrderRef 不自动匹配。
3. 外部不存在 + 覆盖充分 + 无迟到回报/状态变化，才可标记 ResolvedAbsent；否则 NeedsReview。
4. 撤单在途、迟到成交、查询期间状态变化必须重新查询/人工；不得自动重试。
5. 任何未解决 UnknownSend 是证书硬阻断。

### 5.4 受信身份

当前只有 Journal 自述身份与 Harness expected_*；R2 Coordinator Marker 的 recovery/loss/latch 仍为 0。

关闭条件：

1. 独立受信来源（账户/环境/券商/CTP 登录/配置/交易日/合约注册表）。
2. WriterEpoch/RunId/RecoveryEpoch/LossGeneration/LatchVersion 持久化单调分配。
3. 身份匹配 + provenance；CRC32 不是密码学认证。
4. 真实 R2 Marker 必须携带可用 generation；否则 Candidate 只能 NotIssuable/NeedsReview。

---

## 6. CertificateCandidateEvaluation 最小结果语义

优先复用 B0：

- `CertificateCandidateStatus`：`NotIssuable / Incomplete / NeedsReview / Failed`。
- `CertificateValidationIssue`：错误、字段、细节。
- `CertificateEvidenceSet`：identity/replay/coverage/orders/trades/positions/funds/unknown/audit/version/refs。

建议新增（设计，不实现）：

```text
CertificateEvidenceLevel {
  Structural, JournalVerified, SyntheticExternal,
  QueryCompletedCoverageUnknown, TrustedExternalCoverage,
  ReconciledDeclaredScope, CandidateEligible
}

CertificateCandidateEvaluation {
  candidate_id/version,
  status (existing),
  evidence_level,
  production_trust_available = false,
  candidate_structurally_valid,
  scope_id / coverage_version / fence,
  identity/replay/coverage/domain evidence refs,
  blocking_reasons[] / review_reasons[],
  invalidation_reasons[],
  evidence_hash / candidate_hash,
  valid_until / invalidation_token
}
```

语义：

- `EvidenceInsufficient` → `Incomplete`/`NeedsReview`，列出缺失域和硬前置。
- `Conflict` → `Failed`，保留冲突证据，不覆盖。
- `CandidateStructurallyValid` → `NotIssuable` + `production_trust_available=false`；仅表示合成/声明范围结构完整。
- `ProductionTrustUnavailable` → `NotIssuable` + `UntrustedSource`；不得提升为 CandidateEligible。
- **没有任何 `Issued/Valid/ReadyPaused/DispatchEligible` 状态或 token。**

禁止：Candidate 自动清 AuditIncomplete/Kill/Latch、回退 LossGeneration、将 UnknownSend 标记 resolved、将 synthetic 改成 trusted。

---

## 7. 失效与 TOCTOU

### 7.1 立即失效事件

- 新 order/trade/position/funds 事实或状态变化；
- 外部查询后又出现成交/撤单/迟到回报；
- TradingDay 切换、account/contract universe 变化；
- 新 UnknownSend 或 UnknownSend 状态变化；
- AuditIncomplete 新增/变化/未解决；
- LossGeneration 变化或回退；
- Kill/LatchVersion 变化；
- Journal/RecoveryEpoch/WriterEpoch/RunId 变化；
- 查询证据过期、source session/query version 变化；
- Candidate 版本/scope/hash 变化；
- R4 gate 状态变化（未来）。

### 7.2 TOCTOU 设计

Candidate 必须携带 **fence + evidence version**：

- R2 last_event_seq / last_core_sequence / last_ingress_sequence；
- 外部 query end / source revision / watermark / boundary method；
- coverage version / profile version；
- recovery/loss/latch/epoch；
- account/day/contract universe；
- candidate hash/valid_until。

签发/未来 R4 验证时必须重新检查：

1. 当前 Journal 前缀与 fence 未前进（或已包含在 Candidate 中）；
2. 外部 source revision/watermark 未超过 Candidate 边界；
3. 无新经济事实/UnknownSend/Audit/Loss/Latch；
4. coverage 未过期、source session/profile 未变；
5. Candidate hash/version 匹配。

若任何一项变化：Candidate 立即 `NeedsReview`/失效，必须重新查询/重新对账；**不能将一次 Reconciled 永久有效**。

### 7.3 查询与签发之间的状态变化

CTP/外部查询若不提供原子快照或共同水位，必须：

- 重新查询到稳定边界；
- 或标记 `CoverageUnknown/NeedsReview`；
- 不得把不同时刻结果拼接成原子快照；
- 不得在 Candidate 有效期内忽略新回报。

---

## 8. 下一实施阶段规划

### R3-B3A：Funds/多合约与覆盖边界补足（必须先做）

- 范围：扩展内部 Funds 证据字段（balance/margin/frozen/currency/precision）与 account-level contract universe；不改变 CoreLoop 业务语义，只新增投影/证据。
- 交付：全字段资金比较、多合约四桶/冻结/在途、覆盖不足负向测试、缺失/零值/未查询区分。
- 门禁：任何字段缺失/不一致 → NeedsReview/Failed；不得仅凭 available 通过。
- 禁止：真实 CTP、发送、证书签发。

### R3-B3B：受限 CertificateCandidate 纯判定器

- 范围：基于 B3A/B2 证据构造 CandidateEvaluation；provenance、版本、失效、fence、拒绝原因。
- 交付：合成 CandidateStructurallyValid 但始终 NotIssuable；所有硬前置缺失 → Incomplete/NeedsReview/Failed。
- 门禁：synthetic 永不 production trust；无 Ready/Dispatch/Certificate token。
- 禁止：真实签发、Gate、CTP。

### R3-B3C：受信身份与外部查询集成准备

- 范围：真实受信身份/外部源契约、覆盖协议、UnknownSend/Audit/Loss/Latch 来源；不实现发送。
- 交付：生产来源清单、profile、负向矩阵、真实外部查询的受控验证准备。
- 门禁：真实外部事实必须可追溯；无来源不得 CandidateEligible。

### R3-B3D：最终故障验收

- 范围：Candidate 失效、TOCTOU、查询中状态变化、资源/OOM、负向矩阵、Debug/Release/ASan。
- 交付：独立验收证据；仍不签发有效 Certificate。
- 禁止：跳过 B3A 硬证据直接进入 B3B/B4。

建议将 B3A+B3B 合并为“证据补足 + 纯判定器”一个实施包，以减少交接；B3C/D 不得提前。

---

## 9. 最小正负测试矩阵

| 场景 | 预期 |
|---|---|
| 完整合成事实 | CandidateStructurallyValid，但 NotIssuable/synthetic |
| synthetic evidence | 永不 production trust / 永不签发 |
| missing production trust | NotIssuable/NeedsReview |
| Account/TradingDay 不匹配 | Failed |
| 缺少订单/成交覆盖 | NeedsReview |
| UnknownSend | NeedsReview |
| AuditIncomplete | NeedsReview |
| LossGeneration 不匹配/回退 | Failed |
| Kill/Latch 未解除 | NeedsReview/Failed |
| 资金字段缺失 | NeedsReview |
| 资金不一致 | NeedsReview/Failed |
| 多合约覆盖不足 | NeedsReview |
| 迟到成交 | NeedsReview |
| 证据过期 | Candidate invalidated |
| 证据版本变化 | Candidate invalidated |
| Candidate 失效后复用 | Failed/NotIssuable |
| R2 Partial/Failed | NeedsReview/Failed |
| 资源/OOM | ResourceFailure/Failed |
| 结构合法 vs 真实签发 | 必须分栏断言：CandidateStructurallyValid ≠ Issued |

测试必须区分：

- 结构合法；
- Candidate 结构合法；
- CandidateEligible（未来，不可签发）；
- 有效 Certificate（本轮不实现）。

---

## 10. 是否具备受限 Candidate 判定器实施条件

**条件性具备。**

可以实施：

- 合成证据的 CertificateCandidate 纯判定器；
- 证据等级/provenance/版本/fence/失效/拒绝原因；
- 所有硬前置缺失时的 NotIssuable/Incomplete/NeedsReview/Failed 判定；
- 不含发送资格、Gate、真实 CTP 的测试。

尚不具备：

- 真实受信身份/外部覆盖/UnknownSend 解决；
- 完整 Funds/多合约对账；
- Audit/Loss/Latch 生产来源；
- 有效 Certificate 签发与 R4 Gate。

因此：

- **可以开始 R3-B3A/B（受限 Candidate 判定）**；
- **不能开始有效 Certificate 签发**；
- R3-B3C/D 及 R4/R5 仍需独立授权。

---

## 11. 最终判定

**CONDITIONAL PASS。**

设计已完成证据等级、Candidate 门禁、失效/TOCTOU 和阶段规划；可以据此实施受限 Candidate 判定器。条件在于真实受信身份、外部覆盖、完整 Funds/多合约、UnknownSend/Audit/Loss/Latch 生产来源均未建立；任何 synthetic、QueryCompleted、Reconciled 或结构合法都不能升级为有效 RecoveryCertificate/发送授权。

本轮未修改生产源码/测试/CMake，未重跑 741 项全量；未 commit/push/reset/clean。完成本轮后暂停，不进入 R3-B3A/B/C/D、R4 或 R5。
