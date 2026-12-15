# M1D-R3A 外部状态对账、受信身份与 RecoveryCertificate 证据契约

日期：2026-12-12（Asia/Tokyo）  
任务编号：`M1D-R3A-EXTERNAL-RECONCILIATION-CONTRACT`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：契约设计与实施可行性分析。**本轮不修改生产源码/测试/CMake；不实现 R3 对账状态机、RecoveryCertificate、DispatchGate 或真实 CTP；不发送/撤单；不 commit/push/reset/clean。**

---

## 0. 结论

**最终结论：CONDITIONAL PASS。**

- 本契约完整定义了 R3 的外部事实对账边界、受信身份、覆盖证据、未知发送处理、成交去重、四桶持仓/资金核对和 RecoveryCertificate 证据要求。
- 当前源码只具备内部 Journal 重放与本地值契约；**没有真实 CTP、没有外部查询、没有 OMS 外部映射、没有 RecoveryCertificate、没有对账状态机**。
- R3-B0 可以在“基础类型 + 验证函数 + 假外部数据源”范围内实施；**不能在真实受信身份/真实 CTP 查询能力未建立前实施生产恢复**。
- 任何未解决未知发送、覆盖不足、身份不匹配、成交冲突、持仓/资金不一致，都必须保持 NeedsReview/Failed，不得转化为发送资格。

R2 条件性封板基线：commit `8a79c889c20ed47366fbbe8631e6cb24696ead38`，tag `project03-m1d-r2-conditional-sealed`。

---

## 1. 真实源码能力与缺口

### 1.1 已审阅源码

- `include/p03/types.hpp`：强 ID、`ExternalOrderIdentity`、`ClientOrderId`、`OrderIntent`、数量分区 B/H/P/L/V。
- `include/p03/core.hpp` / `src/core.cpp`：`CoreLoop`、`CoreState`、`CoreMode`、`StepResult`、`ObservePosition/Funds/Settlement`、`FutureOperation`。
- `include/p03/oms.hpp` / `src/oms.cpp`：执行/发送/撤单/一致性四维、Q/B/R/E、TerminalProof、CancelState。
- `include/p03/ledger.hpp` / `src/ledger.cpp`：`TradeKey`、`ExecutionLedger`、New/Identical/Conflicting。
- `include/p03/positions.hpp`、`funds.hpp`、`risk.hpp`：四桶、PositionAnchor、外部观察、Proof/Unknown/Excluded、风险视图。
- `include/p03/journal_facts.hpp`、`business_journal_codec.hpp`、`journal_format.hpp`：JournalId/WriterEpoch/RunId/RecoveryEpoch/LossGeneration/LatchVersion、Marker/Digest。
- `include/p03/recovery_facts.hpp`：QueryCoverageIdentity/Scope/Fact、CoverageBoundaryMethod、QueryEndStatus。
- `include/p03/dispatch_facts.hpp`、`order_command_facts.hpp`、`local_dispatch_gate.hpp`：授权/许可事实、VendorRequestIdentity、本地内存 Gate。
- `include/p03/local_sim.hpp`、`local_adapter_session.hpp`：LocalSim 查询、会话/ingress、本地 adapter。
- `src/core_replay.cpp`、`journal_scan.cpp`、`journal_coordinator.cpp`、`journal_worker.cpp`：R1/R2/B3B/B4 已封板路径。
- V1.1 §7/§8/§9/§12/§13、ADR002/005/006/007/008/010、R0 `M1D_RECOVERY_DISPATCH_DESIGN.md`、B3B/B4A-D 文档。

### 1.2 当前真实能力

| 能力 | 现状 | 证据 |
|---|---|---|
| 内部 CoreState Replay | 已有，封板 | `core_replay.cpp`；R2 tag |
| Journal 持久化/确认 | 已有真实文件路径 | Coordinator/Worker/Writer/File；B4B |
| OMS 四维状态 | 本地实现 | `oms.hpp:7-12` |
| 发送维度 | **NotImplemented** | `oms.hpp:8`；`CoreLoop::invariant` 要求 `send()==NotImplemented` 且 `external_identity()` 为空（`core.cpp:455`） |
| 外部订单身份 | 类型存在，**未产生/未持久化/未应用** | `types.hpp:119-125`；`order.external_` 无 setter；`VendorRequestIdentity` 仅值契约 |
| 外部查询 | **无真实 CTP**；LocalSim 同步查询 | `local_sim.hpp:41-53`；`LocalAdapterSession::finish()` 返回 SimQueryResult |
| 外部对账状态机 | **不存在** | `CoreMode` 只有 Ready/Killed/ConflictHalted/BoundaryHalted/AwaitDayEvidence/CapacityHalted（`core.hpp:9`） |
| ObservePosition/Funds | 只保存观察/资金观察，不完成对账 | `core.cpp:381-403`；外部持仓只 push；资金观察可冲突隔离 |
| QueryCoverageFact | 值契约存在，**未被生产路径使用** | `recovery_facts.hpp:32-102`；源码检索无生产使用 |
| RecoveryCertificate | **不存在** | 源码无类型/生成/持久化 |
| AuditIncomplete | **不存在** | 仅 V1.1/ADR008 设计文字 |
| LossGeneration / RecoveryEpoch | 字段/类型存在；Marker 由 Coordinator 写 0 | `journal_coordinator.cpp:299-307`；Replay 只记录非零外部 latch |
| 真实 CTP 发送/查询 | **不存在** | 源码无 `ReqOrderInsert/ReqOrderAction/OnRtnOrder/OnRtnTrade/thost/ws2_32`；`CtpConnect`/`ReconcileExternal` = Blocked（`core.cpp:59-63`） |
| 本地 Gate | 仅内存实验，`memory_prefix` 不是 fsync 证明 | `local_dispatch_gate.hpp:20-22` |

### 1.3 核心问题回答

**进程崩溃后，本地已确定事实**：Journal 已确认前缀中的业务事件、Decision、Digest、订单/成交/持仓/资金/风险的内部状态。  
**需要外部核对的事实**：委托是否已被柜台接受/拒绝、外部订单状态、撤单结果、逐笔成交、持仓/资金真实余额、迟到回报、未知发送、跨交易日结算状态。

本地 ReplayResult 只能证明“内部前缀一致”，不能证明上述外部事实。R3 必须以外部查询/回报证据分别证明，且不能把本地内部一致当作外部一致。

---

## 2. 受信身份设计

### 2.1 当前字段与真实来源

| 字段 | 当前源码 | 产生者/持久化 | 重启后受信来源 | 复用/ABA 风险 | R3 要求 |
|---|---|---|---|---|---|
| JournalId | `journal_facts.hpp:7-11`；Coordinator 由 `config.instance` 派生 `p03.journal.<instance>` | Coordinator 派生；Header 持久化 | **无**；仅 Header/文件名 | 同 instance 重启可复用 | 受信配置/注册表/运维来源；与 account/environment 绑定 |
| WriterEpoch | `journal_facts.hpp:17`；Coordinator 固定 1 | Coordinator；Header/Batch | **无**；只读旧值 | 固定 1，无法区分新 Writer | 持久化单调分配；轮换时旧 epoch 不得复活 |
| RunId | `journal_facts.hpp:19-23`；Marker 固定 1 | Coordinator；Marker | **无**；Marker 声明 | 固定 1，跨重启混淆 | 每次运行唯一；与 account/session/recovery 绑定 |
| InstanceId | `types.hpp:20-25`；`CoreConfig.instance`；ID 前缀 | 配置；订单/Journal 名 | **无**；配置常量 | 复用会导致 ID 冲突 | 持久化实例注册；禁止跨机器复用 |
| TradingDay | `types.hpp:52-56`；CoreConfig/anchor/Marker | 配置；Marker | **无**；仅配置/日历 | 跨日/夜盘混淆 | 交易所日历/结算日受信来源；跨日材料 |
| Contract | `reference_data.hpp:24-37`；`CoreConfig.contract` | 配置；Marker | **无**；仅配置 | 合约换月/同名风险 | 版本化 reference data；合约目录证据 |
| CoreConfig | `core.hpp:13-23`；Marker 完整 config | 配置；Marker | **无**；`expected_config` 仅调用方 pin | 配置漂移 | 受信配置版本/审计；历史配置重建 |
| RecoveryEpoch | `recovery_facts.hpp:14`；Marker 字段 | Coordinator 写 0；无分配 | **无** | 固定 0，旧证书可混淆 | 每次恢复单调增；与 run/loss/latch 绑定 |
| LossGeneration | `recovery_facts.hpp:15`；Marker/RuntimeFault | 本地 Gate/Core 运行时；Marker 0 | **无** | 重启归零风险 | 持久化单调；旧证书不可跨代 |
| LatchVersion | `recovery_facts.hpp:16`；Marker/RuntimeFault/LocalGate | 本地 Gate/Core；Marker 0 | **无** | 重启/清除告警可混淆 | 持久化；与 Kill/Latch 真值绑定 |
| 外部账户身份 | `PositionAnchor.account`/`FundsObservation.account`/`OrderIntent.account`，fixture "acct" | 配置/fixture | **无**；仅 fixture | 账户复用/环境混淆 | 券商/CTP 账户、环境、AuthCode、投资者身份受信绑定 |
| 外部会话身份 | `SourceSessionIdentity` / `AdapterSessionId` 值契约；LocalAdapterSession 生成 local session | LocalSim | **无真实 CTP** | 会话代次复用 | 真实 FrontId/SessionId/登录/结算确认；session epoch |
| 外部订单身份 | `ExternalOrderIdentity`：exchange/order_system_id/front_id/session_id/order_ref | **当前未产生** | 无 | OrderRef 跨 session 重用 | 由 CTP profile 产生并持久化；不猜 ID |
| ClientOrderId | `types.hpp:129-135`；CoreLoop client_orders | 生产者/策略 | Journal | 生产者命名空间冲突 | 生产者命名空间注册；幂等索引 |
| VendorRequestIdentity | `order_command_facts.hpp:7-15` | 值契约；未用 | 无 | 原始请求复用 | 绑定 source session/profile/raw id；CTP OrderRef 映射单独核验 |
| Gate DispatchEpoch | `recovery_facts.hpp:13`；LocalGate | LocalGate 内存 | 无 | 重启归零 | 持久化；与证书/许可绑定 |

### 2.2 受信身份元组

R3 应建立显式：

```text
ReconciliationIdentity = {
  environment, account, journal_id, writer_epoch,
  run_id, instance_id, trading_day,
  contract_universe, core_config_version,
  recovery_epoch, loss_generation, latch_version,
  adapter_profile_version, external_session
}
```

规则：

1. `expected_*` 不得仅由被验证的 Journal 自身提供；必须来自独立受信配置/注册表/签名材料。
2. 身份匹配是必要条件，不是充分条件；CRC32 不是密码学认证。
3. 任何字段不匹配 → `Failed/IdentityMismatch` 或 `EpochMismatch`，不自动修复。
4. `WriterEpoch`、`RunId`、`RecoveryEpoch`、`LossGeneration`、`LatchVersion` 必须单调且持久化；旧值重复出现视为冲突。
5. Harness 的 `p03.journal.7`、epoch 1、run 1、recovery/loss/latch 0 **只是测试常量**，不是生产身份。
6. 稳定语义：上述代次字段必须持久化且单调；重启后只能从独立受信来源重新获得，不能从被验证 Journal 自证。任何不匹配/缺失/回退一律 fail-closed（Failed/NeedsReview），不得自动修复或复用旧值。
7. 当前 Harness-only 字段清单：`JournalId=p03.journal.7`、`WriterEpoch=1`、`RunId=1`、`RecoveryEpoch=0`、`LossGeneration=0`、`LatchVersion=0`、`account="acct"`、`contract=rb2701`、`CoreConfig` 为 synthetic fixture。它们可用于测试，但 R3 生产前必须替换为真实来源。
8. 外部账户/会话/订单身份必须由真实适配器产生；无来源时保持 Unknown/Blocked。

### 2.4 外部对账状态机

与 V1.1 的 BootHalted / Reconciling / Consistent / NeedsReview / Failed / ReadyPaused 兼容；本契约把 Reconciling 细分为 JournalVerified / InternalReplayed / ExternalReconciling，把 Consistent 记为 Reconciled。

| 状态 | 进入条件 | 允许动作 | 禁止动作 | 退出条件 |
|---|---|---|---|---|
| BootHalted | 进程启动 | 加载配置/身份/日历；打开只读 Journal | 开单、外部发送、接管旧 CoreState | R1/R2 身份与 Journal 验证完成 |
| JournalVerified | R1 验证通过；identity/config/trading day/anchor 与受信来源匹配 | 只读扫描、生成 Replay 输入 | 外部查询之外的业务变更、发送 | Replay 完成 |
| InternalReplayed | Replay Complete/Partial；Failed 直接到 Failed | 只读 `state_view`、内部前缀证据 | 把 ReplayResult 当外部一致/证书/Ready | 外部查询开始 |
| ExternalReconciling | 已连接受信外部源或 FakeSource；覆盖模型已声明 | 查询订单/成交/持仓/资金；缓存实时回报；去重；未知发送核对 | 新单、自动重发、自动撤单、自动清 Kill/Latch | 覆盖/一致性/未知发送结论 |
| Reconciled | 所有必需覆盖完整；未知发送已解决；成交去重完成；四桶/资金/风险一致；AuditIncomplete 已处理；证书已持久化 | 生成可验证证书；等待显式复位 | 自动开单、自动解除 Kill/Latch、把证书当发送许可 | 显式复位且 R4 gate 通过 → ReadyPaused |
| NeedsReview | 覆盖不足、查询不可用、未知发送、外部标识冲突、迟到/冲突成交、持仓/资金差异、旧日材料缺失 | 重新查询、补证、人工核对 | 开新单、自动重发、假设外部为空 | 证据闭合 → Reconciled；否则保留 |
| Failed | 身份/epoch 硬不匹配、Journal 不可恢复、不可解释的硬冲突、证书无法绑定当前代次 | 诊断、只读证据保留 | 暴露可接管 state_view、任何发送 | 只能人工/新授权修复 |
| ReadyPaused | 证书有效 + 全部 gate/identity/loss/latch 有效 + 显式复位 | 等待 R4 独立授权 | R3 直接发送 | R4/R5 独立阶段 |

状态不变量：

- `Reconciled` 不是 `Ready`；从 Reconciled 到 ReadyPaused 必须有显式复位和 R4 gate 复核。
- 新 LossGeneration / CallbackLoss / Kill/Latch / 经济事实变化可从 Reconciled/ReadyPaused 回退到 NeedsReview/Failed。
- 任何未知发送、覆盖缺项、queryId/session/recovery/loss 不匹配都不得进入 Reconciled。
- `Complete`/`Partial` 内部 Replay 结果不能单独决定 Reconciled；必须叠加外部证据。
- R3 不实现 ReadyPaused 的实际发送路径；本状态仅作为 R4 输入。

---

## 3. OMS 外部事实模型

### 3.1 当前字段盘点

| 事实 | 当前存在 | 当前限制 |
|---|---|---|
| 本地 OrderId | 是（`types.hpp`） | 单实例；不持久化分配器 |
| ClientOrderId | 是 | 生产者命名空间；当前单策略 |
| CommandId/CancelActionId/ReservationId | 是 | 本地；不证明外部 |
| 外部 OrderRef / FrontId / SessionId / ExchangeId / OrderSysId | 类型 `ExternalOrderIdentity` 有字段 | **未产生、未持久化、未应用到 Order；`order.external_` 恒空** |
| 执行状态 | `ExecutionState` Created/Working/PartiallyFilled/Filled/Canceled/Rejected/NotSent | 本地证据；外部状态映射未实现 |
| 发送状态 | `SendState::NotImplemented` | 无 Queued/Claimed/CallCommitted/Unknown 生产状态 |
| 撤单状态 | `CancelState` None/Requested/Succeeded/Rejected/Unknown | 本地状态；外部查证未实现 |
| 一致性 | InSync/MissingTrades/Unreconciled/Conflict | 本地账本一致性；不等于外部 |
| 成交数量/剩余量 | B/H/P/L/V + Q | 本地；外部累计/逐笔映射未核验 |
| 未确认发送 | **无字段/状态** | 必须新增事实类型（R3-B0/B1） |

### 3.2 设计事实类型（仅契约）

- `LocalOrderKey`：OrderId + ClientOrderId + strategy + account + instrument + day + run/journal/writer。
- `ExternalOrderAlias`：`ExternalOrderIdentity` + `SourceSessionIdentity` + `adapter_profile_version` + observed_at + evidence level + query/certificate ref。
- `ExternalOrderObservation`：外部状态、累计量、剩余量、撤单状态、终端证据、来源、queryId、coverage ref。
- `UnknownSendFact`：本地订单/命令/许可、最后信任状态（Queued/Claimed/CallCommitted 等）、未知原因、首个未知时间、允许的核对路径。
- `OrderConflictFact`：本地/外部字段、冲突类型、保留证据、禁止自动覆盖。
- `OrderReconciliationResult`：Matched / MissingExternal / MissingLocal / Conflict / UnknownSend / NeedsReview。

### 3.3 关联与会话规则

1. 本地订单与外部委托通过 `ClientOrderId` + `VendorRequestIdentity` + `SourceSessionIdentity` + profile + 外部 `ExternalOrderIdentity` 联合关联；不单靠 OrderRef 字符串。
2. 只有唯一、完整、无冲突的外部别名才允许确认同一订单。
3. 相同 OrderRef 在不同 FrontId/SessionId/Exchange/Profile 下不得合并；同一 session 内重复必须按唯一性规则处理；CTP 唯一性 Unknown。
4. 外部存在、本地不存在的订单进入隔离/人工，不自动创建本地订单。
5. 本地存在、外部无对应且覆盖充分时，仍需区分“从未发送/已终止/查询缺页”；不得自动重发。
6. 查询结果与迟到回报冲突时保留双方事实，进入 Conflict/NeedsReview，不覆盖。
7. 终态证明必须来自 `TerminalProof`/外部终端证据；仅状态名/查询成功不等于数量精确。
8. 撤单在途只允许一个明确 `CancelActionId`；未知结果时禁止重复撤单/新单，转人工/复核。
9. 外部查询不可用：NeedsReview，gate 保持关闭；不得用本地 `inFlight=0` 推断无外部风险。

---

## 4. TradeKey 与成交去重

### 4.1 当前实现

`TradeKey`（`ledger.hpp:6-13`）由 `account, day, exchange, scope, trade_id` 组成；`Channel` 明确不进入经济键；`ExecutionLedger`（`ledger.hpp:27-39`）返回 New/Identical/Conflicting；正常/异常账本共享同一去重索引。当前本地测试覆盖重复、冲突、超量 X、迟到成交等。

### 4.2 R3 要求

1. 外部 trade identity scope 必须由 profile 明确：账户、交易日、交易所、原始成交标识范围；不得用价格/时间/数量组合替代唯一 ID。
2. Push 与 Query 使用同一经济键；queryId、channel、接收时间不进入键。
3. 外部补齐成交必须走同一 `ExecutionLedger` 路径，先 classify 再 insert；不得先改持仓再补成交。
4. 同键同内容 → Identical，不重复记仓/扣费；同键异内容 → 保留原记录 + Conflict + 停新单/NeedsReview；不同 trade_id 即使内容相同 → 不同成交。
5. 无外部 trade_id/作用域不完整 → 不可去重，进入 NeedsReview；不得猜测。
6. 成交方向/开平/平今平昨必须与订单意向和四桶一致；外部映射由 CtpProfile 核验，不能机械套用“总量减今仓”。
7. 超 Q 的成交 → 整笔 X/Exception，不挤入正常 B；不静默覆盖已有成交。
8. 迟到成交：按原交易日/原 order 记账一次；已终止订单后的有效成交仍保留并进入 Conflict，不释放未知风险。
9. 当前 CTP TradeID 唯一性/作用域仍 Unknown；R3 必须以 profile 证据决定，Unknown 时保持 NeedsReview。

---

## 5. 四桶持仓与资金对账

### 5.1 当前结构

- `PositionAnchor`：account/instrument/day/epoch/trade_coverage/booked 四桶（`positions.hpp:7-15`）。
- `PositionLedger`：booked/frozen 四桶 + net/gross/available/deficit。
- `ExternalPositionObservation`：四桶 reported、origin、metadata、shape；当前只接受 `p03.fixture.four-buckets.v1`，真实 CTP 聚合映射 Blocked（`positions.hpp:16-24`、`core.cpp:381-389`）。
- `FundsObservation`：account/day/position_epoch/snapshot_id/external_available/coverage proofs（`funds.hpp:23-33`）；`CoverageStatus` Proven/Unknown/Excluded。
- `FundsView`：local_required/proven_cover/uncovered/external_budget；本地预算与外部预算分开（`funds.hpp:34-38`）。

### 5.2 对账设计

1. 外部持仓必须映射到四桶 + frozen/可用量；映射由 CtpProfile 声明，不能用单一“净仓”替代。
2. 对账输入：本地 booked/frozen、H/P/L/V、anchor、未完成委托冻结；外部四桶、frozen、可用、覆盖边界。
3. 差异分类：
   - 可由已核对成交/冻结解释 → 记录证据，仍走显式 apply；
   - 无法解释 → NeedsReview/Failed，不自动覆盖；
   - 硬冲突/负桶/超限 → Failed 或暂停。
4. 资金：`Aext - Σ(Li - min(Li,Ci)) - buffer`；Unknown/Excluded 的 Ci=0；同一 `external_deduction_id` 只能覆盖一个资源；费用/保证金不得重复扣。
5. 本地风险预占与外部可用资金分开校验；仅净仓或两次查询相等不能证明对账完成。
6. 外部观察只代表记录证据；不得直接替换 PositionAnchor/Funds baseline；锚点替换需显式恢复事务与证据。
7. 跨交易日：旧日成交/持仓/结算缺失 → AwaitDayEvidence/BoundaryHalted/NeedsReview；不得自动把旧 CloseToday 改为 CloseYesterday。
8. 查询不可用/覆盖不足/分页缺项 → NeedsReview；不得用空结果证明不存在，除非 profile 明确保证全账户覆盖。

---

## 6. 外部查询覆盖与时间一致性

### 6.1 证据模型

每个外部查询/回报证据至少包含：

```text
AccountIdentity, TradingDay, ContractUniverse,
QueryBegin/QueryEnd, Source, AdapterProfileVersion,
QueryId, RecoveryEpoch, LossGeneration, SourceSessionIdentity,
EvidenceKind (Orders/Trades/Positions/Funds),
OrderCoverage / TradeIdentityScope,
CoverageBoundaryMethod, ExpectedPages, ReceivedPages, MissingItems,
QueryEndStatus, SnapshotConsistency, LiveReportFence,
RawEvidenceRefs, EvidenceVersion, Validity
```

现有 `QueryCoverageFact`（`recovery_facts.hpp:75-102`）已表达大部分形状，但 `validate_shape()` 只证明**格式良好**，明确不代表完整覆盖或恢复资格。

### 6.2 时间一致性

1. 不允许把不同时刻的查询结果拼成“原子外部快照”。
2. 必须使用共同边界：`SimRevisionWithLosslessTail`、`VerifiedStreamWatermark`、`ExternalQuiescenceAndFullHistory` 或人工声明；Unknown 时不得完成。
3. 查询期间新增回报必须缓存/归并，并用 fence/水位证明没有漏记；否则本轮失效、重新查询。
4. `QueryEnd Complete` 不等于覆盖完整；分页缺项、源会话错、queryId/recoveryEpoch/lossGeneration 不匹配、查询中再次丢失 → 本轮失效。
5. 证据版本与有效期必须绑定；任何经济事实/覆盖/摘要变化 → 证书失效。
6. 当前 CTP 的历史范围、共同水位、空结果语义、续传保证均 Unknown；R3 不得预批准真实自动恢复。

### 6.3 当前 LocalSim 边界

`SimQuerySnapshot` 提供 `model_epoch/revision/complete/expected_orders/expected_trades`（`local_sim.hpp:41-53`），是本地同步快照，不是 RecoveryCertificate；不能证明 CTP。R3 的假数据源可复用该形状，但必须显式标注 LocalSimProfile，不得默认映射为真实能力。

---

## 7. 未知发送与撤单处理

| 场景 | 本地事实 | 外部核对 | 允许动作 | 禁止动作 |
|---|---|---|---|---|
| 本地创建、明确未发送 | NotSent/AbortedBeforeCall | 无需外部，但需本地许可证据 | 释放/保留风险按规则；可形成新意图 | 未经证据自动重发 |
| 可能已发送、无确认 | Queued/Claimed/CallCommitted/CallReturned Unknown | 全账户订单/成交/持仓查询 | NeedsReview；等待外部证据 | 重发、假设未发送、清风险 |
| 交易所接受 | 外部 Working/累计量 | 订单 + 成交 + 持仓 | 归并到本地，保留证据 | 仅凭本地 Q 声明一致 |
| 拒绝 | 外部 Rejected/TerminalProof | 订单终态 | 释放按证据；记录 | 覆盖迟到成交 |
| 部分成交 | 外部累计 + 逐笔 | 成交去重 + 持仓 | 正常 B/H/P/L/V 更新 | 以累计替代逐笔记账 |
| 完全成交 | 精确 TerminalProof | 成交全量 + 持仓/资金 | 终态 + 去重 | 重复记账 |
| 撤单请求在途 | CancelState::Requested | 撤单查询/回报 | 只保留一个 action；NeedsReview | 重复撤单/新单 |
| 撤单成功/失败 | 外部终态证据 | 订单终态 + 成交 | 按证据释放/保留 | 用请求响应当成功 |
| 迟到成交 | 原 order/day 成交 | 同键去重 | 记账一次 + Conflict 若需 | 静默丢弃/覆盖 |
| 本地 Journal 缺外部成交 | 本地前缀完整 | 外部查询/账单 | NeedsReview/Failed | 用本地 Complete 宣称外部完整 |
| 本地/外部标识冲突 | 多候选 | 人工/更强证据 | NeedsReview | 猜测合并/自动重发 |
| 持仓/资金不一致 | 本地+外部 | 对账 | NeedsReview/Failed | 自动改锚/自动补单 |
| 跨交易日 | 旧日未知 | 结算/账单/人工 | AwaitDayEvidence/NeedsReview | 自动改旧仓/新仓 |

**任何未解决的未知发送都不得自动重试下单。** ADR008 的 EmergencyCancel 只允许对可靠定位的已有订单撤单，不允许新单、改单、自动平仓或复位开仓；仍须 AuditIncomplete 与外部对账。

---

## 8. AuditIncomplete 与 LossGeneration

当前源码有 `RuntimeFaultState{reasons,latch_version,loss_generation}`（`core.hpp:40-43`）与 Marker 字段，但**没有 AuditIncomplete 类型/持久化**，也没有真实回报队列溢出路径。R3 设计要求：

1. `AuditIncompleteFact` 持久化：原因、首次缺失 ingress seq、范围、源会话、时间、账户/合约范围、查询覆盖要求、`resolved_through`、关联证书、历史保留标志。
2. 普通 QueryEnd、清告警、重连、队列变空不得清除 AuditIncomplete；只有完整外部覆盖 + 证书持久化后才能记录 `resolved_through`，历史事实仍保留。
3. `LossGeneration` 单调递增；每次回调丢失/关键回报投递失败递增；旧证书不能跨代使用；新丢失使当前恢复轮失效。
4. `RecoveryEpoch` 每次恢复尝试单调；证书绑定 run/account/recovery/loss/latch；旧 epoch 页面/证书不可复用。
5. `LatchVersion` 与 Kill/Latch 真值绑定；复位必须比较所有门闩和 loss/recovery 代次，不能凭“曾有证书”开 gate。
6. 当前 `LocalRuntimeFault`/`LocalDispatchGate` 只是本地模型；真实 CTP 回报队列、AuditIncomplete 持久化和证书解除均在 R3/R4 实施。

---

## 9. RecoveryCertificate 证据契约

### 9.1 证书字段（设计）

```text
certificate_id, certificate_version, issued_at,
run_id, account, environment,
journal_id, writer_epoch, recovery_epoch, loss_generation, latch_version,
trading_day, contract_universe, adapter_profile_version,
validated_core_seq, validated_event_seq, validated_ingress_fence,
journal_prefix_evidence (R1 scan + R2 ReplayResult + digest refs),
identity_evidence, config_evidence, reference_data_evidence, anchor_evidence,
external_coverage[] (orders/trades/positions/funds, query id/session/boundary/pages/missing),
oms_unknown_send_resolution, trade_dedup_summary,
position_funds_risk_consistency,
audit_incomplete_summary + resolved_through,
kill_latch_state,
unresolved_items[],
scope, validity, invalidation_reasons[],
raw_evidence_refs[]
```

### 9.2 证明 / 不证明

**证明（仅在证据范围内）**：

- R1/R2 已验证的 Journal 前缀；
- 身份/config/trading day/anchor 与受信来源匹配；
- 声明覆盖范围内的外部订单/成交/持仓/资金已被查询/合并；
- 未知发送已解决或明确列入未解决项；
- 成交已按经济键去重；
- 四桶/资金/风险在声明边界内一致；
- AuditIncomplete/LossGeneration/Latch 已被核对；
- 证书在声明 scope/有效期内可被 R4 验证。

**不证明**：

- 覆盖边界之外的账户/合约/时间；
- 未来状态；
- 真实 CTP 的全部能力/历史/空结果语义；
- 物理掉电持久性；
- 本地 CRC32 的密码学真实性；
- 任何发送/撤单权限。

### 9.3 失效条件

- 新业务/成交/持仓/资金事实改变相关摘要；
- 新 LossGeneration / CallbackLoss / AuditIncomplete；
- Kill/Latch 变化或复位；
- RecoveryEpoch 变化；
- config/anchor/reference data/trading day/profile 变化；
- 查询证据过期、源会话变化、覆盖缺项；
- Journal 前缀变化或新写入；
- 证书版本/scope 不匹配、证书 ID 重用；
- 外部查询冲突未解决。

证书真实性边界：CRC32 只做完整性/一致性校验，不能认证证书未被重写；R3 必须决定受信签名/MAC/受控存储，或明确把证书限定为“同一受信主机/同一受控存储”的本地证据。该选择必须在 R3-B3 前冻结，不能默认 CRC32 可信。

### 9.4 NeedsReview / Failed / 人工

- **NeedsReview**：覆盖不足、查询不可用、未知发送、外部标识冲突、迟到成交、持仓/资金差异可解释但未闭合、旧日材料缺失。
- **Failed**：身份/epoch 硬不匹配、Journal 结构不可恢复、成交键冲突不可解释、四桶/资金硬冲突、证书无法绑定当前 loss/latch、外部事实自相矛盾。
- **只能人工**：外部账单/结算单缺失、CTP 历史范围 Unknown、未知订单无法可靠定位、跨日复杂材料、需要人工确认的撤单/成交异常。

### 9.5 与 R4 的关系

RecoveryCertificate 是 R4 的**输入证据**，不是发送能力。R4 必须在 claim/commit/复位临界区重新检查证书有效性、journal ACK、loss/latch/recovery 代次、Kill/Latch、覆盖和 gate；旧证书不得复活；证书本身不得调用任何 SDK。

---

## 10. R4 DispatchGate 职责边界

- R4 只消费 R3 证书/R2 Journal 证据/R4 gate 状态；R3 不实现 gate，不产生发送资格。
- R4 必须确认：证书 scope 匹配、未过期/未失效、loss/latch/recovery 代次匹配、required journal prefix 已 ACK、Kill/Latch 未闭、无 AuditIncomplete、无未知发送。
- R4 在发送前做最后门闩；R3 的 `Reconciled`/证书不等于 ReadyPaused/发送。
- 任何旧证书、旧 epoch、旧 gate、旧 permit 不得跨重启复用。
- 真实 CTP 发送仍属独立授权（R5）；R3/R4 契约不得默认调用 CTP。

---

## 11. R2 未解决限制的传递

| R2 限制 | R3 必须解决 | R4/R5 前必须解决 | 可保留适用条件 | 说明 |
|---|---|---|---|---|
| 静止文件输入前置 | 是：定义生产快照/静止协议 | 是 | 可作为测试条件保留 | B4B 由 Controller 保证，不是生产协议 |
| Owner ACK 不可由字节反推 | 是：外部对账 | 是 | 保留陈述 | 不得用文件声明 ACK |
| CRC32 非密码学认证 | 是：受信身份/签名/外部证据 | 是 | 保留陈述 | 不得用 CRC 生成可信证书 |
| 无生产受信身份 | 是：B0 | 是 | 测试 Harness 可保留 | 不得把 pin 当生产身份 |
| 无真实掉电验证 | 部分：测试/设计 | 是 | 可保留为未证明能力 | 进程终止不等于掉电 |
| 无 TSan | 部分：并发/队列证据 | 是 | 可保留为未证明能力 | 无 TSan ≠ 已证明安全 |
| 部分崩溃窗口未 Direct | 是：R3-B4 覆盖/接受 | 是 | 可保留为明确限制 | 不得称 30/30 Direct |
| 无生产原子快照 | 是 | 是 | 本地 Sim 可声明 | 不得拼接多时刻查询 |
| synthetic fixture | 是：fake source/真实 profile | 是 | 可保留为测试 | 不等于真实 CTP |
| 无 RecoveryCertificate/Gate/CTP | 是：R3-B3/R4/R5 | 是 | 不适用 | 独立授权 |

---

## 12. R3 最小实施批次与前置门禁

### R3-B0：受信身份与外部证据基础类型

- 范围：新增身份/证据/覆盖/证书 schema 与验证函数；不接入 CTP；不改变 CoreLoop/OMS 行为语义。
- 依赖：V1.1 §7/§12、R0、R2 封板类型。
- 交付：`ReconciliationIdentity`、`ExternalOrderAlias/Observation`、`UnknownSendFact`、`AuditIncompleteFact`、`RecoveryCertificate` 形状、验证/序列化测试。
- 安全不变量：不产生发送能力；不把 ReplayResult/CRC32 变证书；不把 Harness pin 当受信来源。
- P0/P1 阻断：伪造外部 ID、未绑定 loss/latch、证书可由 Replay 单独生成。
- 禁止提前：真实 CTP、SendOrder、Gate 实现。

### R3-B1：外部事实读取适配契约与假数据源

- 范围：`IExternalReconSource`/FakeSource；订单/成交/持仓/资金/覆盖查询；LocalSimProfile 复用。
- 交付：确定性 fake 数据、分页/缺项、queryId/session/recovery/loss 关联、覆盖失败注入。
- 安全不变量：查询成功 ≠ 覆盖；Unknown/缺页 → NeedsReview；假数据不证明 CTP。
- P0/P1：把 fake complete 当真实；忽略 missing_items；跨源拼接。

### R3-B2：OMS/Trade/Position/Funds 对账状态机

- 范围：BootHalted→JournalVerified→InternalReplayed→ExternalReconciling→Reconciled/NeedsReview/Failed；只读 Replay 前缀 + 外部事实；不发送。
- 交付：未知发送处理、别名关联、成交去重、四桶/资金一致性、AuditIncomplete/LossGeneration、自动重试禁止测试。
- 安全不变量：未知不重发；冲突不覆盖；Failed 不暴露可接管状态；Complete 不等于外部完整；不把 ReplayStateView 并入正在运行的生产 CoreLoop，任何状态接管需独立恢复事务/授权。
- P0/P1：自动重发、以查询成功代替覆盖、重复成交、未知释放风险。

### R3-B3：RecoveryCertificate 构造与失效控制

- 范围：证书构造/持久化/验证/失效；不实现 Gate。
- 交付：证书字段、证据引用、loss/latch/recovery 绑定、失效/撤销、NeedsReview/Failed 分支。
- 安全不变量：证书仅覆盖声明边界；旧证书不可跨 loss/recovery/latch；证书不发送。
- P0/P1：CRC-only 证书、Replay-only 证书、旧证书清新故障。

### R3-B4：故障矩阵与最终独立验收

- 范围：测试/文档/证据；可新增测试但不改变生产语义。
- 交付：身份/覆盖/未知发送/成交/持仓/资金/证书失效矩阵；Debug/Release/ASan；独立验收。
- 安全不变量：所有不确定性 fail-closed；不宣称掉电/CTP 真实恢复。
- P0/P1：任何自动重发、错误 Ready、外部事实覆盖本地证据。

真实 CTP 属于 R5 独立授权；R3 不得链接/调用生产 CTP 发送接口。

---

## 13. P0/P1/P2/P3

### P0（若实施错误）

1. 未解决未知发送被自动重试下单。
2. 仅凭 ReplayResult/CRC32 生成 RecoveryCertificate 并开放发送。
3. 覆盖不足/查询失败被当作 Reconciled/Ready。
4. 外部查询失败时用本地 inFlight=0 推断无外部风险。
5. 外部事实覆盖本地 Journal，导致旧意图被重发或风险被清除。
6. 旧证书/loss/latch 抹掉新故障。

### P1

1. QueryEnd Complete 当覆盖完整。
2. 聚合持仓直接当四桶；不核验今昨/方向/冻结。
3. 同一成交在 Push/Query/迟到重放中重复计账。
4. 未知外部订单被忽略/自动创建。
5. 撤单请求/响应被当作撤单成功。
6. 迟到成交/终态冲突不进入 NeedsReview。
7. 未绑定 account/session/profile 的 OrderRef 被合并。
8. 外部资金与本地预算重复扣/重复覆盖。
9. AuditIncomplete/LossGeneration 未持久化/可被清告警清除。
10. 证书不绑定 recovery/loss/latch/journal prefix。
11. 外部观察直接改写 PositionAnchor/Funds baseline。
12. 未 pin 身份/未验证配置即接受文件。

### P2

- CTP 查询历史/空结果/水位/续传/唯一性 Unknown。
- 无真实掉电、TSan、Soak、生产 SLA。
- 无外部账单/结算单解析。
- 跨日/复杂材料人工。
- canonical 实现定义。
- 证书持久化/签名/密钥管理未实现。
- 真实账户/环境/AuthCode/投资者身份未接入。
- 本地 Sim 的 complete 不是外部证书。

### P3

- 文档/图表/命名细化。
- CRC32 仅完整性。
- FakeSource 覆盖范围有限。
- LocalSim 查询与真实 CTP 语义差异。
- 证书 UI/审计展示。

---

## 14. 是否具备 R3-B0 实施条件

**条件性具备。**

可以实施：

- 身份/覆盖/外部事实/未知发送/AuditIncomplete/Certificate 的值契约与验证函数；
- 假外部数据源与覆盖失败注入；
- 不接触真实 CTP、不产生发送能力的测试。

尚不具备：

- 真实受信身份来源（券商账户、CTP 会话、配置/交易日/合约权威来源）；
- 真实 CTP 查询/回报/历史/续水/空结果语义；
- 生产级静止文件快照；
- RecoveryCertificate 持久化/签名/失效的真实运行环境；
- 真实掉电/TSan/Soak/SLA。

R3-B0 前置门禁：

1. 不修改 R2 封板语义；
2. 不实现发送/Gate/CTP；
3. 所有身份/覆盖字段有独立来源或明确 Unknown/Blocked；
4. 测试必须证明 Unknown/缺页/身份不匹配 → NeedsReview/Failed；
5. 不得把 Harness 常量、CRC32、LocalSim `complete` 写成生产受信证据。

---

## 15. 最终判定

**CONDITIONAL PASS。**

R3-A 契约已给出可实施的外部事实模型、受信身份要求、对账状态机、成交去重、四桶/资金核对、覆盖时间一致性、未知发送/撤单、AuditIncomplete/LossGeneration、RecoveryCertificate 和 R4 边界。条件在于：R3 的真实受信身份与外部查询能力尚未实现，CTP 能力仍 Unknown；R3-B0 只能先做基础类型与假数据源，不能宣称真实生产恢复。

本轮按授权暂停，不进入 R3-B0、R4 或 R5；未修改生产源码/测试/CMake；未 commit/push/reset/clean。
