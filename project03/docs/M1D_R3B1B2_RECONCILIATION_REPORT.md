# M1D-R3B1+B2 外部事实适配与安全对账引擎合并实施报告

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R3-B1B2-INTEGRATED-RECONCILIATION`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：R3-B1 读取适配 + R3-B2 独立对账引擎。**未实现 R3-B3 Certificate、R4 DispatchGate、真实 CTP 或发送/撤单；未 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- B1 读取适配、B2 独立对账引擎、10 个专项测试已完成；Debug/Release/MSVC ASan 全量均为 **741/741 PASS**。
- 正常 FakeSource 只在“显式声明的合成覆盖范围”内得到 `Reconciled`；该结果仍标记 `synthetic_evidence=true`、`production_trust_available=false`，不产生任何发送/证书/Gate 资格。
- R2 Failed/Partial、空查询、查询失败、分页缺失、覆盖不足、冲突、错身份、未知发送、AuditIncomplete、Kill/Latch、Generation 异常均被 fail-closed。
- 条件：当前无真实外部覆盖协议、无受信生产身份、无完整资金/多合约映射；真实 R2 Marker 的 recovery/loss/latch 仍为 0，真实 R2 snapshot 不能自动成为 Reconciled。R3-B3 可开始设计，但不能据此签发证书。

---

## 1. Git 基线与实际差异

| 项 | 实测 |
|---|---|
| branch | `main` |
| HEAD | `8a79c889c20ed47366fbbe8631e6cb24696ead38` |
| R2 tag | `project03-m1d-r2-conditional-sealed` |
| tag 解析 | `8a79c889c20ed47366fbbe8631e6cb24696ead38` |
| origin/main | `104fb5e6c00234ef8901235a72896035804a2c77` |
| tracked 修改 | `project03/CMakeLists.txt` |
| 新增未跟踪 | `include/p03/r3_external_fact_reader.hpp`、`src/r3_external_fact_reader.cpp`、`include/p03/r3_reconciliation_engine.hpp`、`src/r3_reconciliation_engine.cpp`、`tests/r3b1b2_reconciliation_tests.cpp`、本报告 |
| 既有未跟踪 | B0 文件、R3A 文档、B0 报告、`.idea/`、`tests/test_header_compile.cpp` |
| R2 源码 | `core_replay.cpp`、`journal_coordinator.cpp` 等封板 SHA256 未变 |

关键源码 SHA256：

```text
07F1EF91887E592C8242DDA1BD25CC26C68361340F755B9B38016522606B598E  project03/CMakeLists.txt
920C4AFD322F83C90CA5109C76177541A52D7FFE891C09CD76F84CA30A3404CE  project03/include/p03/r3_external_fact_reader.hpp
682A389E6A14D110D1073E90CD362309723C3C320B463F4E5D70DB445EDC6C6C  project03/src/r3_external_fact_reader.cpp
85C7A7A601948C1736203ECE768A9C106E177C83C462FA596B25C96BCD24D4AA  project03/include/p03/r3_reconciliation_engine.hpp
5F39A68B5BB782DEE5BE14116F0A4896B0FFBD90B6C56D2C16441CC2CC06606D  project03/src/r3_reconciliation_engine.cpp
7A075A9901FB9D9941E0AA1231E93A016942BFCD22E6F7F3ED6BEB83173FF71D  project03/tests/r3b1b2_reconciliation_tests.cpp
B13BF9EF7D0515DC2BAF355612DD80EA0BA8E0C5CBD51F9CCF55CF320135F45B  project03/src/core_replay.cpp（R2 封板）
EAD8859AE1D37B8099D95CC64A08E572698002602F9B07164F1FFA4BE47502E7  project03/src/journal_coordinator.cpp（R2 封板）
```

未修改 B0 类型、CoreLoop、OMS/Risk/Funds/Position、Journal Writer/Worker/Scanner/Replay、V1.1/ADR。

---

## 2. B1 外部事实读取适配接口

### 2.1 接口

`include/p03/r3_external_fact_reader.hpp`：

- `ExternalFactRequest`：身份、QueryId、kinds、account/day/contract universe、observation version、max items。
- `ExternalFactResponse`：query executed、source error、origin、coverage、orders/trades/positions/funds/unknown sends。
- `ExternalFactReader`：同步 `std::function<ExternalFactResponse(const ExternalFactRequest&)>`；**无网络、无 CTP、无线程、无发送**。
- `ExternalFactReadResult`：状态、coverage/facts、issues、duplicate/conflict 计数、synthetic 标志。

### 2.2 状态区分

| 状态 | 含义 |
|---|---|
| `NotQueried` | 查询未执行 |
| `QueryFailed` | 查询/来源异常、coverage 查询失败 |
| `Empty` | 查询成功但无事实；**不证明不存在** |
| `Partial` | 查询未结束、分页不足、position/funds 未观察 |
| `CoverageUnknown` | boundary Unknown、missing items |
| `Conflict` | 身份/作用域/序号/成交冲突 |
| `InvalidEvidence` | B0 结构验证失败 |
| `ResourceFailure` | 容器/分配超限 |
| `FactsValidated` | 结构、身份、作用域、顺序 valid；**仍不证明覆盖充分** |

B1 每项事实绑定 account、day、contract、source/session、query kind、boundary、coverage metadata。不同 kind 的 coverage 必须 epoch/session/profile/day/boundary 兼容；否则 Conflict。`QueryCompleted` 仍不等于 `CoverageComplete`。

---

## 3. B2 对账引擎

`include/p03/r3_reconciliation_engine.hpp` + `src/r3_reconciliation_engine.cpp`：

- `make_internal_snapshot(const ReplayResult&, const RecoveryIdentityFact&)`：只读复制 R2 `state_view` 的订单、成交、四桶、frozen、FundsView、fault/mode 与 coverage；不修改 CoreLoop/Journal。
- `reconcile(request)` 返回 `ReconciliationResult`，包含 10 个 domain、issues、blocking/review 计数、`synthetic_evidence`、`production_trust_available=false`。
- **没有 ReadyPaused、RecoveryCertificate、DispatchEligible 字段。**

输入：R2 内部快照、B0 身份、B1 外部读取结果、显式 synthetic coverage acceptance、UnknownSend/Audit/Kill/Latch。

---

## 4. OMS/成交/持仓/资金对账算法

### 4.1 OMS

- 本地订单仅通过 `OrderObservationFact.local_order` 关联；无 local id 的外部订单 → NeedsReview。
- 本地订单无外部观察 → NeedsReview。
- 外部别名必须完整匹配 exchange/OrderRef/FrontId/SessionId/OrderSysId/SourceSession；同一 OrderRef 不同 session 不合并。
- 同一外部别名映射到多个本地订单 → Failed；同一本地订单多个不同别名 → Failed。
- 状态、累计成交、剩余、原始数量、撤单状态不一致 → NeedsReview/Failed；本地 Created 不被外部 Working 自动确认。
- 未知发送不重试；`unknown_send_retry_permitted()` 恒 false。

### 4.2 成交

- 复用 B0 `TradeObservationFact` / `TradeKey` / `compare_trade_observations`。
- 同 key 同经济内容重复只计一次；同 key 异内容 → Failed。
- 外部成交无本地 order、外部成交不在内部前缀、内部成交无外部观察 → NeedsReview。
- 不向生产 Position/Funds 补账；只做对账判断。

### 4.3 四桶/资金

- 外部 position 必须 Observed，contract/account/day 在覆盖内；booked/frozen 四桶与内部快照逐桶比较；in-transit 非零 → NeedsReview。
- 额外 contract、未观察、缺失、数量差异 → NeedsReview。
- 外部 funds 必须 Observed；internal observation 必须存在；external available 必须匹配 internal external budget；local_ok/external_ok/uncovered 必须满足；否则 NeedsReview。
- 不使用浮点或任意容差；金额/数量为整数并有上限。
- 限制：内部 FundsLedger 当前只暴露 external_available/view，尚无 balance/margin/frozen 的本地可比字段；B2 对这些字段只做 B0 结构化验证，**未完成全经济口径的资金四字段对账**。多合约内部映射仍为单合约 CoreLoop。

---

## 5. UnknownSend / AuditIncomplete / Generation

- 任何 UnknownSend（包括 B0 的 Resolved 状态）→ NeedsReview；无 retry API。
- UnknownSend 必须绑定当前 run/journal/coverage identity；不匹配 → Failed。
- AuditIncomplete active → NeedsReview；空证据不能清除；active→inactive 必须 coverage + certificate-candidate refs + resolved_through。
- LossGeneration/LatchVersion/RecoveryEpoch 不匹配或回退 → Failed；loss/latch 内部领先身份 → Failed。
- Kill active → NeedsReview；latch 版本不匹配 → Failed；不自动解除 Kill/Latch。

---

## 6. Reconciled / NeedsReview / Failed 精确条件

### Reconciled

必须同时满足：

1. R2 snapshot available、ReplayStatus Complete、decisions_complete、digest_coverage_complete；
2. 无 unknown exposure、risk deficit、evidence loss、runtime fault；
3. 身份 A/B valid，run/instance/day/account/contract/config/recovery/loss/latch 与内部/coverage 匹配；
4. coverage acceptance accepted、synthetic origin、basis/version 完整；B1 FactsValidated、非 Empty、query complete、boundary compatible、无 issues；
5. 所有本地订单有唯一外部观察，状态/数量/撤单一致，无 alias/observation 冲突；无外部-only 本地缺失；
6. 成交集合一一对应，重复相同成交去重，无冲突；
7. 外部 position 四桶/frozen 与内部一致，无 in-transit/额外 contract；
8. 外部 funds Observed，internal funds observation 存在，available/view 一致且资金视图充足；
9. 无 UnknownSend、AuditIncomplete、Kill、Latch/Generation 异常。

该状态仍标记 `synthetic_evidence=true`、`production_trust_available=false`，**不是交易发送许可**。

### NeedsReview

覆盖不足/空查询/查询失败/分页缺失/边界 Unknown、R2 Partial、digest 未完成、未知发送、外部 order/trade 缺失、迟到/未匹配成交、position/funds 差异、Audit active、Kill active、本地 Created 与外部 Working 等。

### Failed

R2 Failed/无 state、身份/交易日/账户/合约/配置/run/generation 硬不匹配、B1 Conflict/InvalidEvidence/ResourceFailure、成交同 key 异经济内容、别名冲突、审计/Generation 回退、latch 不匹配等。

---

## 7. 正负测试证据

R3-B1/B2 专项 **10/10 PASS**：

- `R3B1_reader_distinguishes_query_states`：正常/空/失败/部分/覆盖不足/状态变化/缺页/未查询/异常/资源上限/account/day 错。
- `R3B1_reader_dedup_aliases_and_observation_order`：重复成交 Identical、冲突成交 Conflict、观察回退 Conflict、未知订单、UnknownSend retry=false。
- `R3B2_normal_fake_reconciles_only_within_declared_scope`：合成覆盖范围内 Reconciled，仍 production_trust=false。
- `R3B2_r2_failed_and_partial_never_reconcile`：R2 Failed/Partial/digest gap 不 Reconciled。
- `R3B2_coverage_states_and_empty_are_not_reconciled`：空/失败/部分/覆盖不足/状态变化/缺页/冲突/账户/交易日/资金不一致。
- `R3B2_order_unknown_and_alias_conflicts`：缺失外部、外部-only、同一本地多别名、同一别名多本地、Created 未发送。
- `R3B2_trade_duplicate_late_and_conflicting`：重复去重 Reconciled、迟到/缺失 NeedsReview。
- `R3B2_positions_funds_unknown_send_audit_and_kill`：持仓/资金/内部 funds/UnknownSend/Audit/Kill/Latch。
- `R3B2_identity_and_generation_fail_closed`：错 account/day/run/config、TrustedProduction、缺失身份、generation 回退。
- `R3B2_real_r2_snapshot_is_read_only_and_not_auto_promoted`：真实 `JournalCoordinator` 生成 Journal + `replay_journal_file` + `make_internal_snapshot`；snapshot available/Complete；与 FakeSource 组合不自动 Reconciled。

相关专项 **183/183 PASS**（R3B0+B1/B2、RECOVERY_FACTS、DISPATCH_FACTS、CORE_REPLAY、JOURNAL_COORDINATOR、R2B4B、SCAN、CODEC）。

---

## 8. Debug/Release/ASan 结果

| 配置 | 结果 |
|---|---|
| Debug | **741/741 PASS**，exit 0；聚合 739 cases / 0 failed / 99,365 assertions |
| Release | **741/741 PASS**，exit 0；739 / 0 / 99,365 |
| MSVC ASan | **741/741 PASS**，exit 0；739 / 0 / 99,351；stderr 0；无 ASan marker |

- `/W4 /WX`：三配置 warning C=0、error C=0、error LNK=0。
- ASan 配置：`/fsanitize=address /Zi`，`/INCREMENTAL:NO`，`ASAN_OPTIONS=abort_on_error=1`。
- TSan 未执行（MSVC 不提供；环境无 clang/g++/WSL）。未声称并发无竞态。
- 证据目录：`project03/evidence-local/r3b1b2/20261212_{debug,release,asan}/` 与 `20261212/`。

---

## 9. P0/P1/P2/P3

### P0

无。引擎不修改 CoreLoop/Journal/OMS，不发送/撤单，不生成证书/Gate/Ready。

### P1

未发现。未知发送不重试；空/失败/部分查询不 Reconciled；R2 Failed/Partial 不提升；冲突/错身份/Generation 回退 fail-closed；Failed 不产生可接管状态。

### P2

1. B2 只接受 **synthetic FakeSource + 显式测试 acceptance**；无生产外部覆盖协议。
2. 真实 R2 Marker 的 recovery_epoch/loss/latch 仍为 0，真实 snapshot 不能自动满足 B0 身份；B3 前必须建立 production generation identity。
3. 内部 FundsLedger 无 balance/margin/frozen 的本地可比字段；B2 只比较 available/external budget，未完成全经济资金对账。
4. 内部 CoreLoop 单合约；多合约外部 position 仅能 NeedsReview，未实现多合约完整对账。
5. 无真实 CTP 查询/回报、无真实订单/成交外部映射。
6. 无 TSan、掉电、Soak/SLA。
7. 无 RecoveryCertificate、DispatchGate。

### P3

1. `ReconciliationIssue` 是扁平值，未做层级化根因收敛。
2. B1/B2 的 coverage acceptance 是测试输入，不是生产证明。
3. 观察冲突目前以 NeedsReview 为主，部分可细分为人工/自动补证类别。
4. 真实 R2 snapshot 的 `journal` 由调用方身份提供，ReplayResult 本身不携带 JournalId 独立来源。
5. 资金四字段未映射；报告已明确，不宣称已对账。

---

## 10. 是否具备 R3-B3 设计/实施前置条件

**设计：具备。实施：条件性具备。**

可进入 R3-B3 设计：

- B1/B2 已有明确的外部事实域、coverage、UnknownSend/Audit/Generation fail-closed、Reconciled/NeedsReview/Failed 语义。
- 可基于现有 `CertificateEvidenceSet`/B0 类型设计 CertificateCandidate、失效条件和 R4 边界。

实施前置：

1. 受信生产身份/RecoveryEpoch/LossGeneration/LatchVersion 来源；当前 R2 Marker 固定 0，不能直接签发证书。
2. 真实外部覆盖协议（或明确只允许 synthetic 证书候选）。
3. 完整 position/funds 映射（balance/margin/frozen、多合约、frozen/in-transit）。
4. AuditIncomplete/LossGeneration 的真实持久化与回报丢失路径。
5. 证书不可由 ReplayResult/FakeSource 单独生成；需要独立授权、证据绑定和失效控制。
6. R4 Gate 仍不得由 R3 自动启用；真实 CTP 仍属 R5。

---

## 11. 最终判定

**CONDITIONAL PASS。**

R3-B1/B2 的读取适配、对账引擎、覆盖/冲突/UnknownSend/Audit/Generation 安全边界和正负测试已完成；三配置全量通过；无 P0/P1。条件在于：合成覆盖 acceptance 不是生产证明、真实 R2 generation identity 不足、资金/多合约映射不完整、无真实 CTP/TSan/掉电。完成本轮后暂停，不进入 R3-B3/B4，不签发 RecoveryCertificate，不实现 R4 Gate，未 commit/push/reset/clean。
