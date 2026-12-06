# M1D-R0 · Recovery / JournaledDispatchGate 架构衔接设计

日期：2026-12-06。仅设计；未改生产源码/测试/CMake/V1.1/ADR，未实现 Recovery Scanner、RecoveryCertificate、JournaledDispatchGate 或真实发送。

## 1. 已实现事实与尚缺能力

### 已实现（真实源码/已封板）
- **Journal 格式**：`journal_format.*` 编解码，header/batch/record/trailer/CRC；`journal_file_win.cpp` 写/同步/关闭、零进度、CloseFailed/CloseUnknown。
- **顺序 Durable/ACK**：`journal_writer.cpp:33-84` append；`:85-108` 仅 sync 成功推进 durable；`:110-133` ACK 语义（C2）。
- **有界 Admission/Queue**：`journal_admission.cpp:23-34` memory_size（含 vector capacity/payload）、`:49` max_pending、`:118-168` 预算/QueueFull/回滚；`bounded_queue.hpp` 固定 slots。
- **单 Writer Worker**：`journal_worker.cpp` admit 原子化（`:74-83`）、publish prepare→nothrow commit（`:86-101`）、Fault close-first（`:109-121`）、复合 Snapshot（`:306-326`）、Owner ACK（`:329-356`）。
- **故障/崩溃/资源证据**：C3-E2 进程内故障矩阵、E3 子进程崩溃窗口只读观察、E4 资源边界/持续 burst；Debug/Release/ASan 565/565。

### 仅有设计契约 / 值模型（不可当实现）
- `recovery_facts.hpp`：`RecoveryEpoch`/`QueryCoverageFact`/`SourceSessionIdentity` 等**值契约**；`validate_shape` 仅形状校验，`:95` 明示“well formed 不代表 coverage 或 recovery eligibility”。
- `dispatch_facts.hpp`：`DispatchAuthorizationFact`/`DispatchPermitFact` 及状态；`:46-47` 明示“NOT authorization capabilities，无 claim/TryCommitCall/SDK 路径”。
- `local_dispatch_gate.hpp`：本地内存实验；`:20-21` 明示 `memory_prefix` **不是 Writer/fsync attestation**，无 SDK 入口/证书/reopen；`:105-113` 仅内存前缀/epoch/心跳检查。
- ADR006/007/008、V1.1 §5.3-5.4/§8/§11.1/§12 为已批准契约，不是代码实现。

### 尚未存在
- 生产 **Recovery Scanner / recoveredSeq**、BootHalted→Reconciling 恢复编排、快照持久化、目录/父目录 fsync 验证。
- **RecoveryCertificate** 生成/校验/持久化；外部查询覆盖执行（当前只有 fact 形状）。
- **JournaledDispatchGate** 与 Writer/ACK、恢复证书、lossGeneration/latchVersion 的真实接线。
- 真实 CTP/WebBridge/发送；`oms.hpp:8,26` `SendState::NotImplemented`；`core.cpp:59-63` 仅 CtpConnect/ReconcileExternal=Blocked，其余（SendOrder/RestoreSnapshot/Reactivate 等）=NotImplemented。
- AuditIncomplete/auditGapUnresolved 的运行时机制（ADR008 设计；M1A 请求返回 NotImplemented）。

## 2. Recovery 可信证据模型

证据层级（强→弱，不可越级）：

| 级别 | 事实 | 崩溃后可否重建 | 用途 |
|---|---|---|---|
| E6 | 外部覆盖/对账 + 已持久化 RecoveryCertificate | 否（需重新收集） | 允许 Consistent/ReadyPaused（未实现） |
| E5 | Owner ACK（进程内） | **否** | 运行时释放发送效果；不持久化 |
| E4 | Published Durable Snapshot（进程内） | **否** | 运行时可信前缀；不持久化 |
| E3 | FlushFileBuffers 成功返回（进程内） | 否 | 当前 Windows 同步契约证据 |
| E2 | 连续、CRC/尾标有效的完整批次前缀（recoveredSeq） | **是**（文件） | 重建业务状态的输入；不证明曾 fsync/ACK/发送 |
| E1 | Header 合法（identity/epoch） | 是 | 文件身份校验 |
| E0 | 文件存在/可读 | 是 | 无业务意义 |

规则：
- 重启唯一直接观察是 **E0-E2**；`recoveredSeq` 可包含崩溃前未确认的完整批次，但**不得**改标为 durable/acknowledged，也不得作为重发清单。
- 旧进程 ACK/durable 不恢复；旧意图一律按 Unknown 处理，**不自动外发**（ADR006/V1.1 §12.2）。
- 只有损坏位于**最终未提交尾部**才可在保存证据后截断并重新同步；中段校验失败、序号空洞、同序号异内容、跨 identity/epoch 混合 → Failed，禁止自动“修复”或取 maxSeq。
- 恢复边界必须 fail-closed：证据不足保持停报；`query coverage` 不足/源会话错/缺页 → NeedsReview。

## 3. 崩溃与不确定性分类（映射 C3-E3）

| C3-E3 窗口 | 文件可观察 | 崩溃前进程内事实 | 恢复处置 |
|---|---|---|---|
| admission_only | header | 仅 admission | 丢弃；非持久化 |
| partial_record / partial_trailer | 不完整 batch | 无完整提交 | 保留坏尾证据；仅最终尾部可截断；不发送 |
| batch_written_no_sync | 完整可解码 batch | Flush **未调用** | 可纳入 recoveredSeq；重新同步；旧意图 Unknown |
| synced_before_publish | 完整 batch | Flush 成功、publish 未做 | durable 发布事实丢失；按 Unknown 旧意图处理 |
| durable_published_no_ack | 完整 batch | durable 已发布、未 ACK | ACK 丢失；不得重发；需外部/新意图 |
| acked_then_crash | 字节与上行相同 | ACK=Accepted | ACK 不持久化；重启无法重建；文件无 ACK 标记 |
| queued_residue | 仅已写前缀 | 排队/在飞丢失 | 队列非持久化；不当作事实 |
| 中段损坏/序号空洞（新增） | 后续不可信 | — | **Failed**，停止自动恢复 |

## 4. 恢复 ↔ OMS / Risk / CoreLoop 接口边界

- **阶段**（V1.1 §12.4）：BootHalted（全部门禁关闭）→ 加载配置/合约 → 校验日志/快照 → 重建 CoreState → 连接 → Reconciling（活动委托、唯一成交、四桶、冻结、资金）→ Consistent/NeedsReview/Failed → ReadyPaused → 显式复位 → Ready。
- **重建输入**：E2 前缀的 coreSeq/input/decision/reservation delta/send intent；未来快照（coreSeq=S，须被持久前缀覆盖）；外部查询证据（未实现）。
- **不确定性分类**：坏尾、中段损坏、序号空洞、同序号异内容、identity/epoch 不符、有 intent 无结果（CallCommitted/未知）、未识别外部订单/成交、回报队列丢失（CallbackLoss/lossGeneration）。
- **幂等重放**：coreSeq 连续、每条已提交输入恰好一次；成交按身份去重；重复/终态不重复应用；`ReplayRunner` 只比较计算意图与记录意图，不加载可外发网关。
- **已知/未知发送**：有 intent 无结果=Unknown；禁止按“有意图无结果”重发；`DefinitelyNotSent` 仅在获证后释放预占。
- **日志与业务不一致**：隔离/Conflict/NeedsReview，保持门禁关闭；不得静默改写。
- **单写者隔离**：恢复与运行 Writer 不并发；新运行使用新 writerEpoch；旧 epoch 许可不复活。
- **失败阻断**：证据不足/重建失败 → 保持 BootHalted/NeedsReview/Failed，禁止 DispatchGate 开启。

## 5. JournaledDispatchGate 发送许可的必要条件

发送许可是以下**同时成立**的交集（任一不满足即禁止）：

1. **许可生命周期**（ADR007）：Queued→Claimed→CallCommitted→CallReturned 或 AbortedBeforeCall；同一短临界区；SDK 调用在锁外；每许可至多一次调用。
2. **Journal 资格**（ADR006）：同一 journalId/writerEpoch 的 **acknowledgedSeq ≥ requiredJournalSeq**；不是 admitted/written/durable 单独可替代；Poisoned/旧 epoch 无效。
3. **门禁**：open、dispatchEpoch 匹配、lossGeneration/latchVersion 匹配、无 CallbackLoss、心跳/容量/计数器未耗尽。
4. **业务与风险**：RiskEngine/OMS/reservation 检查通过、未 Kill/暂停、scope/strategy/run 匹配、自成交检查通过、命令未过期。
5. **恢复就绪**：仅当 RecoveryReadiness 有效（Consistent + **已持久化** RecoveryCertificate 且 recoveryEpoch/lossGeneration/latchVersion 与当前一致）；否则关闭。
6. **禁止发送**：仅 admitted、仅 written、仅 durable、ACK 缺失、门禁关闭/旧 epoch、审计缺口未解、恢复 NeedsReview/Failed、存在未解释旧发送意图。

明确：`LocalDispatchGate` 的 `memory_prefix` 不是 Writer/fsync/ACK 证明；真实 Gate 必须接入 Writer/Worker 已发布 ACK，而非内存前缀。

## 6. Fail-closed 行为

- 任何不确定：关闭新单门禁、禁止新 claim、禁止旧意图自动重发/自动重开、保留风险与身份。
- Journal Fault：Poisoned + close-first；已 CallCommitted 保留在途风险；仅 ADR008 允许对可可靠定位旧单受限 EmergencyCancel，置 AuditIncomplete/auditGapUnresolved，尝试≠成功。
- 崩溃重启：BootHalted；只重建 E2 有效前缀；旧意图 Unknown；需外部对账。
- 覆盖不足/CTP 能力 Unknown：NeedsReview，保持停报；不以 `inFlight=0` 或空查询证明外部静止。
- 禁止：maxSeq 放行、ACK 重建、由文件推导发送许可、旧证书清除新 lossGeneration。

## 7. 阶段拆分与测试方案

**R1 · 只读恢复扫描（无发送）**
- 输入：C1 格式 + C2/C3 前缀契约 + E3 崩溃样本。
- 允许：新增 recovery 模块（只读 span→前缀/错误分类）+ 测试；不改 Writer/Worker/CMake 生产语义（可加 test target）。
- 不变量：仅连续 CRC/尾标有效前缀；仅最终尾部可截断；中段/空洞/异内容 Failed；identity/epoch 校验；不产生 ACK/发送事实。
- 测试：复用 E3 八窗口 + 中段损坏/空洞/重复序号；断言永不超额、永不生成发送许可。

**R2 · CoreState 重建与重放（仍无发送）**
- 输入：R1 前缀 + OMS/Risk 真实类型。
- 允许：把已提交输入重放为 CoreState；ReplayRunner 比较意图；只读集成。
- 不变量：恰好一次、成交去重、未知/冲突保留、不伪造持仓/成交；snapshot 必须被连续前缀覆盖。
- 测试：A12/J01-J07；缺口/损坏/重复；意图差异定位。

**R3 · RecoveryCertificate 与外部对账契约（仍无真实发送）**
- 输入：R2 + 覆盖事实模型（`recovery_facts.hpp`）。
- 允许：证书事实生成/校验/持久化（写入连续前缀）、NeedsReview/Failed、RecoveryReadiness 契线；不接真实 SDK。
- 不变量：证书只能覆盖同一 recovery/loss 代次；证书不得仅由文件推导；旧证书不能清新故障；CTP Unknown 不自动恢复。
- 测试：覆盖不足/缺页/源会话错/中途再丢失/证书落盘后才 ReadyPaused。

**R4 · JournaledDispatchGate（FakeSdk/LocalSim，无真实发送）**
- 输入：R1-R3 + ADR006/007。
- 允许：Gate 与 ACK/证书/lossGeneration 接线；K/B/I/R 交错；`TryCommitCall` 线性化。
- 不变量：仅 acknowledgedSeq 覆盖 + 全部门禁才 claim；每许可一次调用；旧 epoch/旧证书不复活；SDK 锁外。
- 测试：K01-K07、fault/stop、缺证书/缺 ACK 全部禁止、无重复调用。

**R5 · 真实 CTP/WebBridge（单独授权，不在 R1-R4）**
- 需 verified profile/capability、真实覆盖与恢复；在 R3/R4 完成前不得启动；不得用 LocalSim 证明真实能力。

顺序强制：**Recovery 证据（R1-R3）先于发送许可（R4）先于真实发送（R5）**。

## 8. P0/P1/P2 风险

- **P0（若实现错误）**：旧意图重发（重复订单）；ACK/Certificate 伪造；maxSeq 放行；中段损坏自动跳过；旧 epoch/旧证书复活；由 durable-only 放行发送。
- **P1**：仅凭可解码=已持久化；仅凭内存前缀放行；覆盖不足仍恢复；identity/epoch 混用；snapshot 未被日志前缀覆盖；AuditIncomplete 被清除。
- **P2**：stop_for 真实 OS 挂起析构；TSan 未执行；无长期 Soak/P99；物理掉电/torn write/FS 崩溃/硬件缓存未验证；目录 fsync 未实现；跨机器 fencing 不在范围。

## 9. 第一实施阶段（R1）前置条件

1. C2/C3-D 语义冻结，R1 只读、绝不产生发送/ACK/durable 声明。
2. 严格使用 C1 解码器与现有 CRC/尾标；中段错误即 Failed。
3. 复用 C3-E3 test-only crash probe 与只读扫描；不新增 Recovery 语义到 DispatchGate。
4. 明确 evidence 目录与独立日志；不改历史 evidence。
5. 设计确认 recovery 模块归属（建议新 `p03_recovery` 目标）与只读输入接口（`std::span<const std::byte>` + 期望 identity/epoch）。
6. 不实现真实 CTP；不将 LocalSim 结果当真实能力。

**结论：R0 设计完成。具备启动 R1（只读恢复扫描）的前置条件；R1-R3 完成前不得实现真实发送或 JournaledDispatchGate。**
