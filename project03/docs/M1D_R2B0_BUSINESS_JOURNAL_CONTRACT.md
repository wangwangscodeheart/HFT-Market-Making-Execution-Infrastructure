# M1D-R2B0 · 业务事件 Journal 契约与确定性重放证据设计

日期：2026-12-06。仅设计；未改生产源码/测试/CMake、未实现 Codec/Producer/Replay/Snapshot/证书/发送。

## 0. 结论先行

**R2-B0 设计 PASS；可进入 R2-B1（仅 Codec/契约测试，不改生产路径）。** R2-B2（生产 Producer 接线）需单独授权。**不改变** C1/C2/C3 的 Header/Record/Batch/Trailer/CRC/Durable/ACK 线格式；只在既有 Record 的 `payload` + `schema_version` 上定义业务语义。

## 1. 基线

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = origin/main = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 真实类型：`BusinessEvent`（`core.hpp:53-55`）、`StepResult`（`:66-75`）、`CoreState`（`:76-104`）、`CoreConfig`（`:13-23`）、`CoreLoop`（`:108-155`）。
- 无生产业务 Journal producer（grep 仅命中 persistence/测试）；R2-A 已记录。

## 2. 业务事件 → 状态变化确定性映射

所有 16 种 `BusinessEvent` 都必须作为 **输入尝试** 记录（包括 Reject/Blocked/NotImplemented），因为 `step` 对每次调用推进 `ingress_sequence_`，critical 输入还会推进 `sequence_`/command 并可能 quarantine（`core.cpp:193-237`）。仅记录“已应用”事件会导致 `ingress/sequence/quarantine` 无法精确重放。

| 事件（稳定 kind id） | 关键字段 | 状态变化 / 路径 | ID/Sequence | 可能错误 | 外部副作用 |
|---|---|---|---|---|---|
| 1 SubmitOrder | intent(account,instrument,day,side,offset,price,qty)、session、clientId?、strategy? | 建 Order+reservation+client_orders+order_times（`core.cpp:246-281`） | order/reservation/command | 多条 Error（`validate/apply`） | 无（发送未实现） |
| 2 ReferenceMark | price | mark/time | command | InvalidInput | 无 |
| 3 WorkingReport | EvidenceHeader | order working/accepted（`:286-291`，`oms.cpp:82-89`） | command | 信任/身份/冲突 | 无 |
| 4 CumulativeReport | header + quantity | booked/lower_bound/stream（`oms.cpp:40-59`） | command | EvidenceConflict 等 | 无 |
| 5 TerminalReport | header + proof(kind,exact?) | terminal/final（`oms.cpp:60-81`） | command | EvidenceConflict | 无 |
| 6 TradeReport | Trade(key+order+instrument+side+offset+qty+price)+stamp+channel | execution dedup/insert、book、positions（`core.cpp:309-346`） | command | Duplicate/EvidenceConflict/UnknownOrder 等 | 无 |
| 7 RequestCancel | order | cancel action（`oms.cpp:97-103`） | cancel/command | Unknown/Duplicate/Capacity | 无 |
| 8 CancelReport | header+action+state | cancel state（`oms.cpp:104-118`） | command | WrongIdentity/Conflict | 无 |
| 9 OrderTimeout | order | mark_unknown + ConflictHalted（`:362-366`） | command | UnknownOrder | 无 |
| 10 KillRequested | — | mode Killed（`:367-370`） | command | — | 无 |
| 11 DayBoundary | next_day | proposed_day/mode（`:371-380`） | command | WrongTradingDay | 无 |
| 12 ObservePosition | observation(day,id,reported[4],account,instrument,origin,metadata,shape) | external_positions（`:381-390`） | command | Blocked/Untrusted/Identity | 无 |
| 13 ObserveSettlement | observation(day,record,reported_total,account,origin,metadata) | settlements（`:391-398`） | command | 同上 | 无 |
| 14 ObserveFunds | observation(account,day,posEpoch,snapshotId,external_available,origin,coverage,metadata) | funds.observe（`:399-403`） | command | Blocked/Conflict | 无 |
| 15 RequestFutureOperation | operation | Blocked/NotImplemented，无业务效果（`:413-414`） | command | Blocked/NotImplemented | 无 |
| 16 LocalRuntimeFault | scope+instance+fault(reasons,latch,loss) | runtime_fault/mode（`:404-411`） | command | Blocked/Duplicate/Conflict | 无 |

当前证据边界：`trade_evidence_mode` 仅 Fixture/Simulator；`ObservationMetadata` 仅接受 `LocalFixture`/`fixture.*`（`core.cpp:24-29`），真实外部观测为 `UntrustedEvidence`；`SendState::NotImplemented`（`oms.hpp:8,26`）。因此 R2 只能重放 Fixture/Simulator 事实；真实交易/外部事实依赖 R3。

## 3. 业务 Payload Schema（v1）

外层不变：`JournalRecord{type, schema_version, sequence, payload}`（`journal_format.hpp:35-40`）。v1 约定：

- `record.type`：`TxInput`=1、`TxDecision`=2、`StateDigest`=5、`RecoveryMarker`=6。`DispatchIntent`=3/`ReservationDelta`=4 留给后续（R4/派生）。
- `record.schema_version` = 业务 schema 版本（v1=1）；必须非 0（decoder 已校验）。
- 编码：小端、定宽、无 padding、无 C++ 内存布局；字符串 = `u16 len + UTF-8 bytes`（len≤128；`shape`≤64；calendar windows/coverage 数量 `u16`，上限 256/4096）；bool=`u8(0/1)`；enum=`u16` 显式稳定值。
- 上限：单 record payload ≤ `journal_max_record_payload`(1 MiB)；单 batch ≤ `journal_max_batch_bytes`(16 MiB)；records/batch ≤4096。超限/溢出→解码失败，不得部分重放。

**TxInput（每个 input attempt 一条）**：`u16 event_kind`（上表稳定 id，禁止用 `variant::index()`）、`u64 event_seq`（从 1 连续）、`u64 logical_time`、事件全部字段（按表）。`RequestFutureOperation` 记录 operation；`LocalRuntimeFault` 记录 scope/instance/fault。

**TxDecision（紧跟其输入之后，可在后续 batch）**：`u64 event_seq`、`u64 core_sequence`、`u64 ingress_sequence`、`u8 admission`、`u16 error`、`u8 applied`、`u8 flags(has_command/has_order/has_cancel)`、对应 Id(instance/serial)、可选 `u32 canonical_crc32`（仅关键边界，避免每事件昂贵）。

**StateDigest（周期/批次边界）**：`u64 through_event_seq`、`u64 core_sequence`、`u32 canonical_crc32`、`u64 canonical_size`。

**RecoveryMarker（必须是 batch 1 的第一条 record）**：`u32 config_digest`、`u64 run_id`、`u64 initial_event_seq=1`、`u32 initial_canonical_crc32`、**完整 canonical CoreConfig 字节**（有界，≤64 KiB；含 instance/next_order/contract/calendar/anchor/risk/capacity/strategy/trade_mode）及其长度；`recovery_epoch/loss_generation/latch_version`（初始值；R2 仅保存，不据此授权）。outer header 的 journalId/writerEpoch 为权威，marker 必须一致。

**版本/失败策略**：未知 `schema_version` 或 `event_kind` → `UnsupportedSchema/UnknownEventKind` → **Failed**（语义未知，不能安全重放）；未知多余字节 → Failed（v1 严格）；迁移 = 新版本新 codec，按 record 版本逐条解码，混合版本各自支持，未知版本 Failed。**重复/冲突**：`event_seq` 必须逐 1 递增，重复/乱序→`ReplayConflict` Failed；业务重复由 CoreLoop 判定（`TradeKey`、`client_id`），记录的 `StepResult` 必须匹配；batch/record 重复/gap 由 R1 处理。

## 4. Write-Ahead 顺序（核心决定）

- **A**：Input → Journal Admission → Durable Publish → Owner ACK → `step`。优点：状态转移必有已持久输入，重放精确；代价：每输入/批次等待持久化（V1.1 §12.1 已承认延迟）。
- **B**：Input → `step` → Journal → Durable。**拒绝**：崩溃窗口会丢失已应用输入，重放无法还原，可能把“未记录结果”误当未发生。
- **C（采纳）**：分阶段——**EventIntent 走 A（durable+ACK 后才 step）**；StepOutcome/StateDigest 在 step 之后记录（可后续 batch，最优努力或按边界持久）。即“**输入 phase = A**，输出 phase = C”。这样既有精确重放，又保留结果审计/分歧检测。

| 崩溃窗口 | 行为 |
|---|---|
| 1 事件未入 Journal | 未 step；无状态；安全 |
| 2 Admission 成功、未 Durable | 不 step（等待）；崩溃丢失输入；无状态/无副作用 |
| 3 Durable、未 ACK | 不 step；重启重放会应用该输入；**不自动发送** |
| 4 Durable+ACK、未 step | 重启重放应用；无外部发送 |
| 5 Step 完成、结果未 Journal | 输入已持久；重启重算；确定性一致则恢复；NeedsReview（审计） |
| 6 结果已 Journal、未 Durable | 同 5；不依赖结果记录重放 |
| 7 Step/Journal Fault、Stop 竞争 | Fail-closed：停止新输入、门禁关闭、只重放持久前缀；尾部保留证据 |
| 8 重放重复观察同一事件 | batch/`event_seq` 恰好一次；`TradeKey`/`client_id` 去重；冲突→Failed/NeedsReview |

不得因 Admission 成功宣称状态已持久化；不得自动重发历史交易意图；不得在重放期间外部 I/O/发送。

## 5. StepResult / ID 确定性

- ID 由 `IdSequence` + 事件顺序 + 配置确定性产生：order 起始 `config.next_order`，command/cancel 起始 1，reservation 起始 2，anchor resource=`instance/1`（`core.cpp:42-46`）。全量重放从 batch 1 起始必重现。
- `SubmitOrder` 生成的 OrderId/ReservationId、`RequestCancel` 的 CancelActionId、`command`、`sequence_`、`ingress_sequence_`、`last_time_` 必须记录并比对；`StepResult` 全字段（error/applied/command/core_sequence/ingress_sequence/admission/order/cancel）记录。
- 非 critical Reject 只推进 ingress；critical evidence Reject 推进 command/sequence 并 quarantine；两者都记录，确保 `ingress`/quarantine 一致。
- `canonical_state()`（`core.cpp:481-525`）含 sequence/last_time/IDs next/mode/flags/positions/orders/trades/funds/quarantine/observations；用于周期 `StateDigest` 的 CRC32（非密码学、非证书）。不一致→停止重放（Failed）。
- 重放只调用 `CoreLoop::step`；禁止回调、真实发送、外部查询、File I/O；结束后 DispatchGate 仍关闭。

## 6. Config / Anchor / TradingDay

RecoveryMarker 必须持久化完整、可重建 CoreLoop 的配置（不得用当前进程默认值）：
- `instance`、`next_order`；
- `Contract`：instrument/product/exchange/version/day/low/high/tick_step/min_lots/max_lots/lot_step/synthetic_fixture；
- `TradingCalendar`：version + windows(civil_date,begin,end,trading_day)；
- `PositionAnchor`：account、instrument、day、epoch、trade_coverage、booked[4]；
- `RiskLimits` 全字段；`CapacityLimits` 全字段；`strategy`；`trade_evidence_mode`；
- 初始 `canonical_state` CRC（构造+recompute 后）与初始 `event_seq=1`。
- `TradingDay`：contract.day==anchor.day（构造强制）；DayBoundary 是输入事件；跨日必须显式记录。
- `LossGeneration/LatchVersion`：`RuntimeFaultState` 由 `LocalRuntimeFault` 事件重放；初始值写入 marker；R2 不据此授权/R3 不混入。
- 任一 digest/anchor/identity/epoch 不匹配 → **Failed**；不得重放历史交易日数据。

## 7. Snapshot 决策

**v1 选择 A：完整 Journal 从 batch 1 全量重放。**
- 依据：无 Snapshot 实现（`RestoreSnapshot`=NotImplemented，`core.cpp:59-63`）；RecoveryMarker+全量事件足以确定性重建；避免 Snapshot 覆盖/证书复杂度。
- 要求：batch 1 第一条为 RecoveryMarker；`initial_event_seq=1`；日志必须从可信 Anchor 开始；缺少最早事件/无 marker → Failed；`Clean` 字节前缀不证明业务事件覆盖完整；暂不承诺恢复耗时 SLA。
- `canonical_state()` **不是** Snapshot（`core.cpp:481-482`）。B（先 Snapshot）留待 R2-D/M4；届时须含 CoreState+四类 IdSequence+sequence/ingress/last_time+config digest+已覆盖 boundary，且 boundary 必须被连续持久前缀覆盖。

## 8. Recovery 状态与外部事实隔离

- 阶段：BootHalted → Scanning(R1) → Replaying(R2) → [Reconciling(R3)] → Consistent/NeedsReview/Failed → ReadyPaused。
- R2 只到 **Replaying 输出**：`ReplayedCoreState` + `ReplayDivergence/CoverageSummary`；**不是** RecoveryCertificate / DispatchEligible。
- 保持：无真实发送、不自动重启策略、不自动撤单/补单、不解锁 Kill/Latch、不抹除 AuditIncomplete、不把 NeedsReview 改 Ready、不以 maxSeq 宣称外部覆盖完成。
- 外部事实/真实 CTP 覆盖 Unknown → R2 仅内部重放；R3 前不得自动恢复真实发送。

## 9. 生产 Producer 接入边界（仅设计）

新增 **JournalCoordinator**（位于 CoreLoop 之外、单写者事件入口）：
1. 接收 `BusinessEvent + LogicalTime`；2. 序列化 TxInput（event_seq 连续）；3. `JournalWorker::admit`（有界）；4. 等待该 batch **durable 已发布**（`snapshot().last_durable` 覆盖）并由 Owner `acknowledge`；5. 调 `CoreLoop::step(event, time)`；6. 记录 TxDecision（后续 batch，最优努力/边界持久）；7. 周期 StateDigest；8. 任何 admit/durable/ACK 失败→不 step、fail-closed；step 异常→记录并停止。

- CoreLoop 保持纯确定性状态机；**不把文件 I/O 塞进 step**；不新增线程/无界队列（复用 Worker 的有界队列）；背压由 admit 结果传递。
- 单写者：Coordinator 是唯一 step 调用者/Owner；Worker 是唯一文件写者。
- ACK/线性化：step 在输入 ACK 之后；decision 记录输入 batch boundary。
- 无循环依赖：Coordinator → CoreLoop+Worker；CoreLoop 不依赖 Coordinator。
- 发送：无；`SendState::NotImplemented`；R2-B2 不得引入发送路径。
- 失败：Journal 在 step 后 fault→停止（输入已持久，重放可重算）；不得继续无条件推进。

## 10. 最低故障测试矩阵（映射）

| # | 测试 | 阶段 | 依赖 |
|---|---|---|---|
|1-4|Schema round-trip、版本、缺/超长字段、非法枚举/长度|B1|Codec|
|5-6|同输入/config/time 重放完全一致、SubmitOrder ID 一致|B3|StepHarness|
|7-10|成交去重、Reject/错误一致、Kill/LossGeneration、DayBoundary|B3|StepHarness|
|11-16|重复/冲突事件、Sequence gap、Anchor/Config/StateDigest 不匹配|B3|R1+Replay|
|17-20|Durable 前/后、Step 后结果前、Journal Fault 与 Step 竞争|B2/B4|Producer+fault|
|21|R1 TailIncomplete 输入|B3|R1|
|22|文件完整但业务覆盖缺失（无 Marker/事件缺）|B3|Replay|
|23-24|重放期间外部发送=0、恢复后 Gate 关闭|B3/B4|Replay|

## 11. 阶段划分

- **R2-B1（Codec/契约测试）**：新增 `journal_business_codec`（schema/encode/decode/config_digest）+ 测试/CMake；不改 CoreLoop/Worker/Producer；不变量：严格解码、无部分重放、上限/溢出安全；P0/P1：错误接受非法输入/溢出；停止：codec 测试全绿。
- **R2-B2（Producer/Step 编排）**：新增 JournalCoordinator + 显式 opt-in 接线 + fault 测试；不改 CoreLoop 语义；不变量：input durable+ACK 才 step、单写者、无发送；P0/P1：step-before-durable、丢输入、发送路径；前置：B1 + **生产接线单独授权**；停止。
- **R2-B3（纯内部 Replay）**：R1 prefix → decode → StepHarness/CoreLoop 重放 → 比对 StepResult/canonical digest；不改生产语义；不变量：失败即停、无 maxSeq、无外部 I/O；P0/P1：跳过损坏/忽略分歧；停止。
- **R2-B4（确定性/崩溃/最终验收）**：崩溃窗口、故障、证据；不变量同前；P0/P1 任一；停止。
- **禁止**将 R3 Certificate / R4 DispatchGate 混入 R2。

## 12. 风险

- **P0**：不完整日志恢复并开放发送；自动重发旧意图；成交重复计账；错配置/错交易日判 Consistent。
- **P1**：业务覆盖缺口放行；ID/序号不确定；StateDigest 分歧忽略；Journal Fault 后 Core 无条件推进；破坏 C1/C2/C3 外层契约；schema 枚举漂移（禁止 `variant::index()`）。
- **P2**：全量重放耗时/文件大小；schema 演进；ACK/编排背压；未做系统级 Soak/TSan。

## 13. 必须回答的问题

1. 记录哪些 BusinessEvent？**全部 16 种输入尝试**（含 Reject/Blocked/NotImplemented）+ RecoveryMarker/TxDecision/StateDigest。
2. 记录哪些 StepResult/ID/Time？LogicalTime、event_seq、StepResult 全字段、command/order/cancel IDs、sequence/ingress、config/anchor digest、周期 canonical CRC。
3. 确定性重放？同 config/anchor + 事件顺序 + time + ID 序列；全量从 batch 1；逐步比对 StepResult/IDs/StateDigest；任何不一致 Failed。
4. Producer 接入？CoreLoop 之外的 JournalCoordinator；不进入 step。
5. Durable 与 Step 先后？**Input durable+ACK 之后才 step**；decision/digest 在 step 后。
6. 崩溃窗口？§4 表；全部 fail-closed、不重发。
7. Snapshot？v1 不做，全量重放；Snapshot 延后。
8. 阶段？B1 Codec → B2 Producer → B3 Replay → B4 验收。
9. 改变已封板格式？**否**；只新增 payload schema 与 Producer。
10. 具备 R2-B1 条件？**是**（Codec-only）。R2-B2 需生产接线授权。

**结论：PASS**（R2-B0 契约完成；可进入 R2-B1 Codec/契约测试；R2-B2 生产接线需独立授权；不实现任何生产代码）。
