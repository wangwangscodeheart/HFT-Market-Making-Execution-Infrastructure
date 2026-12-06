# M1D-R2A · CoreState 确定性重放契约（源码审查与设计）

日期：2026-12-06。仅设计；未改生产源码/测试/CMake、未实现重放、未生成证书/发送资格。

## 0. 结论先行

**当前 Journal 不足以重建 CoreState。** Journal 目前只有 Batch/Record 的字节框架与 CRC（`journal_format.hpp:31-75`），**没有任何生产代码**把 `BusinessEvent` 序列化为 Journal 记录，也没有任何生产代码调用 `JournalWriter/JournalWorker` 写入业务事件（grep 仅命中 persistence 内部与测试）。CoreLoop 也完全不知道 Journal（`core.hpp/core.cpp` 无 journal 引用）。因此 R2-B **当前不可实施**；必须先批准并实现“业务事件 Journal 信封 + 生产 producer”。R2-A 结论：**CONDITIONAL PASS**。

## 1. 真实源码与事件证据映射

`CoreLoop::step(BusinessEvent, LogicalTime)`（`core.cpp:193-237`）是同步、确定性的单写者状态机；`apply`（`:238-417`）按事件修改 `CoreState`（`core.hpp:76-104`）。当前证据映射：

| 事件（`core.hpp:53-55`） | 期望 Journal 语义 | 状态变化 | 现有 Journal 证据 |
|---|---|---|---|
| SubmitOrder | TxInput（intent/session/clientId/strategy） | 建 Order/reservation/client_orders/order_times（`core.cpp:246-281`） | **无** |
| ReferenceMark | TxInput | mark/time（`:282-285`） | **无** |
| WorkingReport | TxInput | order working（`:286-291`） | **无** |
| CumulativeReport | TxInput | booked/lower_bound/stream | **无** |
| TerminalReport | TxInput | terminal/final | **无** |
| TradeReport | TxInput（含 TradeKey） | execution dedup/book/positions（`:309-346`） | **无** |
| RequestCancel / CancelReport | TxInput | cancel action/state | **无** |
| OrderTimeout | TxInput | unknown/conflict | **无** |
| KillRequested | TxInput | mode Killed | **无** |
| DayBoundary | TxInput | proposed_day/mode | **无** |
| ObservePosition/Settlement/Funds | TxInput（外部事实） | external observations/funds | **无** |
| LocalRuntimeFault | TxInput（simulator） | runtime_fault/mode | **无** |
| RequestFutureOperation | TxInput（记录 Blocked/NotImplemented） | 无业务效果（`:413-414`） | **无** |
| 每次 step 结果（IDs/coreSeq/ingress/admission/error） | TxDecision/StateDigest | 重放校验 | **无** |
| Config/anchor/contract/calendar/risk/profile | RunConfig 记录/摘要 | 构造 CoreLoop 的输入 | **无**（header 仅 journal/epoch/sizes） |

`LocalQuoteRunner` 注释明确“no worker thread, clock, SDK or **journal**”（`local_quote_runner.hpp:58`）；其 `LocalCoreCall{BusinessEvent input; StepResult result;}`（`:26`）与 `verify_local_quote_trace`（`local_quote_replay.cpp:73-92`）是**内存**重放/校验的先例，但不是持久化证据。

## 2. 当前可恢复 / 不可恢复状态

**可确定性重建（仅当存在完整业务事件 Journal 时）**：`orders`、`client_orders`、`positions`（四桶）、`executions`（按 `TradeKey`，`ledger.hpp:6-40`）、`funds` 资源与观测、`quarantine`、`external_positions`、`settlements`、`order_times`、`mark`、`proposed_day`、`mode`、`unknown_exposure`、`risk_deficit`、`evidence_loss_count`、`runtime_fault`；以及 CoreLoop 的 `sequence_`、`ingress_sequence_`、`last_time_`、四个 `IdSequence`（`core.hpp:130-137`）。前提：**同一 CoreConfig/anchor + 逐条 event + LogicalTime**。

**仅部分重建**：ID 序列/序号/时间需要显式记录（`CoreState` 不含它们；`canonical_state()` 含 next serial，`core.cpp:522-523`）；外部事实（持仓/结算/资金/成交）重放得到的是“当时记录的外部证据”，不是当前真实外部状态。

**必须外部对账**：真实委托/成交/持仓/资金、未知发送、审计缺口（AuditIncomplete/lossGeneration）——见 §7。

**当前完全不可恢复（因无证据）**：所有 CoreState；Journal 中只有框架，没有业务记录。

## 3. Snapshot / Journal coverage 契约

- **现状**：没有 Snapshot 实现。`FutureOperation::RestoreSnapshot` 仅枚举（`core.hpp:50-51`），`capability` 返回 NotImplemented（`core.cpp:59-63`）；`canonical_state()` 明示“not a durable snapshot or cryptographic audit record”（`core.cpp:481-482`）。无 snapshot 文件/格式/标识/版本。
- **契约（R2 起步）**：无 Snapshot → **从 batch 1 全量重放**；Journal 必须包含初始 anchor/config 摘要。
- **未来 Snapshot（若授权）**：必须包含 CoreState + 四类 IdSequence next/exhausted + `sequence_/ingress_/last_time_` + config/anchor 摘要 + 已覆盖 batch boundary；边界必须是完整、已被连续持久前缀覆盖的 batch；只重放 S 之后的连续 batch；冲突→Failed。
- 当前不得声称“生产快照恢复可用”。

## 4. 重放顺序、幂等性与故障安全

- **输入**：R1 `Clean`/`Empty`/`TailIncomplete` 的 verified prefix（`journal_scan.hpp`）；`r2_eligible` 只是评估前置条件，不是 durable/ACK/发送许可。
- **顺序**：按 batchNo/firstSeq 严格递增；batch 是原子重放单位，batch 内按 record 顺序；每条业务事件恰好应用一次。
- **确定性**：`step(event, recordedTime)`；同一 CoreConfig/anchor；记录并比对 `StepResult`（command/order/cancel/core_sequence/ingress/admission/error）与生成 ID；周期性比对 `canonical_state()` 摘要。任一不一致→Failed（非确定性/配置不匹配），不得静默继续。
- **幂等**：成交按 `TradeKey` 去重（`ledger.hpp:6-40`，`core.cpp:316-338`）；`SubmitOrder` 仅在带 `client_id` 时有 `ClientRequestKey` 去重（`core.cpp:247-253`）——**无 client_id 的重复提交不是幂等的**，只能依赖 Journal 恰好一次与 batch 序列；绝不重放同一 batch 两次。
- **禁止**：maxSeq 放行、跳过损坏、自动截断（除 R2 明确保留尾部证据后由后续阶段决定）、自动重发旧意图、重放期间外部 I/O、重放结束打开 DispatchGate。
- **TailIncomplete**：只重放已验证前缀，保留尾部证据，标记 NeedsReview；不得静默抹除。

## 5. Core / OMS / Risk / Funds 恢复边界

- **CoreLoop**：单写者、同步 step；重放只是重放历史输入，不产生新外部效果。`RequestFutureOperation` 仍返回 Blocked/NotImplemented（`core.cpp:413-414`）。
- **OMS**：`Order` 由事件确定性重建；`SendState::NotImplemented`（`oms.hpp:8,26`），**当前不存在发送/未知发送事实**；不得在 R2 引入发送许可。
- **Risk**：`RiskEngine` 为纯计算（`risk.hpp`），`recompute` 派生冻结/资源/defiict（`core.cpp:172-192`）；确定性重建，但依赖同一 risk limits/config。
- **Funds/Positions**：`FundsLedger`/`PositionLedger` 为确定性账本；外部观测（`ObserveFunds/Position/Settlement`）只是记录的证据，重放不证明外部真实。
- 重放得到的**内部一致状态** ≠ 已外部对账确认状态。

## 6. 与外部对账的依赖

必须外部对账：真实活动委托、逐笔成交、四桶持仓、资金/冻结、未知发送、审计缺口。V1.1 §12.4/§12.6 要求覆盖证据与已持久化 RecoveryCertificate 才能 Consistent/ReadyPaused；当前 CTP 覆盖能力 Unknown，故不得自动恢复。R2 只产出“重放结果 + 分歧/缺项清单”，不产出证书/发送资格。

## 7. 缺失的业务 Journal 事件及影响

缺失（需新增 schema，**不改变 C1/C2/C3 的 batch/trailer/durable/ACK 线格式**）：
1. 业务事件信封（事件 tag + 全部字段 + LogicalTime），覆盖全部 `BusinessEvent`。
2. 每次 step 的结果事实（IDs、core_sequence、ingress_sequence、admission、error）。
3. RunConfig/anchor 摘要（contract/calendar/anchor/risk/strategy/trade-mode/profile 版本；建议 canonical string + CRC32，非密码学证书）。
4. 周期性 `StateDigest`（`canonical_state()` + CRC）用于重放校验。
5. 运行身份：journalId/writerEpoch（header 已有）+ recoveryEpoch/lossGeneration/latchVersion（ADR008/§12.6；当前未实现）。
6. 恢复标记 `RecoveryMarker`（新 writerEpoch，不复活旧许可）。

影响：没有 1-3，重放不可能；没有 4，无法检测静默分歧；没有 5-6，无法安全区分恢复代次与审计缺口。新增这些是**新业务语义**，需独立授权；不得修改已封板格式。

## 8. R2 实施阶段划分

- **R2-B0（阻断前置，需授权）**：业务事件信封 + RunConfig 摘要 + StepResult/StateDigest 编解码；新模块；round-trip/全事件种类/边界测试；不接生产写路径、无发送。
- **R2-B1**：日志 producer 集成（CoreLoop/runner 写路径）；必须保持 ADR006（acknowledgedSeq 覆盖 requiredJournalSeq 才可发送）且当前发送仍 NotImplemented；单写者/连续 batch；无外部 I/O。需明确生产改动授权。
- **R2-C**：重放引擎（R1 prefix → decode → step → 比对 StepResult/canonical_state）；StepHarness 确定性测试；TailIncomplete/Corrupt/Identity/Epoch/Gap 全部 fail-closed；无发送/证书。
- **R2-D**：Snapshot/coverage（若授权）；否则显式记录“仅全量重放”。
- **R2-E**：R2 验收；输出内部状态 + 分歧/缺项；不进入 R3/R4。

每阶段设定：输入契约、允许改动、不变量、fail-safe、确定性测试、P0/P1 阻断、停止条件。**R3 Certificate / R4 DispatchGate 不得混入 R2。**

## 9. 必须回答的架构问题

1. 当前 Journal 足以重建 CoreState？**否**（只有框架，无业务事件、无 producer）。
2. 哪些可完全重放？在“完整业务事件 Journal”前提下的本地 CoreState 全字段 + CoreLoop 序号/ID/时间。
3. 哪些只能部分重建？外部事实（持仓/结算/资金/成交）仅重放记录证据；ID/序号需显式记录。
4. 哪些必须外部对账？真实委托/成交/持仓/资金、未知发送、审计缺口、恢复就绪。
5. 是否存在已发送但本地未知？**当前不存在**（`SendState::NotImplemented`，无发送路径）；M1C/R4 后必须由 Journal 记录 intent/permit 结果并保持 Unknown、禁止重发。
6. 成交去重证据充分？`TradeKey` + 完整 `Trade` 充分（若已 Journal）；当前未记录。
7. Risk/Funds/Position 确定性恢复？是（同 config/anchor + 事件），但外部观测只代表记录证据。
8. 需增加业务 Journal 事件？**是**（§7 的 1-6）。
9. 是否影响已封板 C2/C3？**否**——不改 batch/trailer/durable/ACK 线格式；只新增 record payload schema 与 producer。
10. R2-B 前阻断项？§11。

## 10. P0/P1/P2 风险

- **P0（若实现错误）**：旧意图重发、maxSeq 放行、ACK/证书伪造、durable-only 放行、重放重复 SubmitOrder（无 client_id）导致重复订单、重放期间外部 I/O。
- **P1**：config/anchor 不匹配未检测；ID/序号非确定性未检测；TailIncomplete 静默截断；snapshot 未被持久前缀覆盖；外部观测被当作真实。
- **P2**：stop_for OS 阻塞、TSan/Soak、物理掉电/torn write、目录 fsync、真实 CTP 覆盖 Unknown。

## 11. 是否具备 R2-B 实施条件

**否。** 阻断项：
1. 业务事件 Journal 信封/RunConfig 摘要/StepResult 语义未批准、未实现（R2-B0）。
2. 无生产 journal producer；写路径集成未授权。
3. 无 Snapshot；全量重放需先保证 batch 1 起完整事件链。
4. ID/序号/LogicalTime 的记录与校验语义未定义。
5. 外部对账/证书（R3）与发送许可（R4）尚未建立。

**结论：CONDITIONAL PASS**（R2-A 契约与缺口分析完成；R2-B 需先批准并实现 R2-B0 业务事件 Journal 契约与 producer，且不得借此修改 C1/C2/C3 已封板语义）。
