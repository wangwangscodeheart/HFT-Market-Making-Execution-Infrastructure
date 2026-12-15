# M1D-R2B2A JournalCoordinator 最终独立验收

日期：2026-12-07。本轮只读源码审查、独立全新构建与执行、故障/边界探针；未修改生产源码/测试/CMake，未 commit/push/reset/clean，未进入 R2-B3/B4，未实现 RecoveryCertificate/DispatchGate/真实发送。

## 1. 实际 Git 状态

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；分支 `main`；HEAD = `104fb5e6c00234ef8901235a72896035804a2c77`；`origin/main` 同 commit。
- 本轮未新增源码/测试/CMake 修改；工作区沿用已验收候选：
  - tracked M：`project03/CMakeLists.txt`（R2-B2A 接线）、`project03/tests/journal_worker_tests.cpp`（C3 测试竞态修复）、`project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`（一行生命周期澄清）。
  - untracked：`journal_coordinator.hpp/.cpp`、`journal_coordinator_tests.cpp`、R2-B2A/C3/本验收报告、`.idea/`、`test_header_compile.cpp`。
- `git diff -- project03/src project03/include` 为空：已封板 C1/C2/C3、JournalWorker/Admission/Writer/File/Core 无 tracked 修改。
- 源码 SHA256（本轮实测）：
  - coordinator.cpp `546C1F40…3464F78`
  - coordinator.hpp `B74352BE…EDA277A`
  - coordinator tests `4DCB4548…2CF6EE`
  - journal_worker.cpp `EDDDDA45…9E771`
  - core.cpp `500E6D40…DBE9B`
  - codec.cpp `613FA547…F4C3`
  - admission.cpp `79600F59…EFAAE`

## 2. Write-Ahead 线性化核查

真实路径（`src/journal_coordinator.cpp`）：

1. `submit`：`event_seq` → `encode_business_input`（`:371-388`）。
2. `admit_record(TxInput)`：record sequence = `produced+1`，batch = admission 的 `next_batch`，previous_last = `produced`（`:166-193`）。
3. `wait_durable(input_boundary)`：要求 `last_durable.writer == boundary.writer`、`batch >=`、`last >=`（`:29-33`、`:195-217`）。
4. `acknowledge(input_boundary)`：完整 `{identity, batch, last}` 送 Worker；分类 Accepted/Duplicate/Stale/WrongIdentity/WrongEpoch/InvalidBoundary/Future/NotDurable（`:219-262`）。
5. ACK 后 `post_ack_precheck`：Worker 仍 Running 且 `last_acknowledged` 覆盖输入 boundary（`:410-421`）。
6. 仅此后 `CoreLoop::step`（`:425-437`）。
7. `BusinessDecision{event_seq, input_batch, input_last_sequence, StepResult}` → admit→durable→ACK（`:441-476`）。
8. 可选 StateDigest 同序（`:479-532`）。

结论：不存在先 step 后确认 TxInput durable 的路径；不存在用裸 sequence 单独放行；输入由完整 Boundary 证据覆盖。`Decision` 持久化后 `decision_durable=true`；`StateDigest` 持久化后 `state_digest_durable=true`。

### Boundary / event_seq / journal sequence

- Journal 记录序列 = `produced_sequence+1`（`:175-177`）；业务 `event_seq` 独立（`:379-380`）。
- Decision 保存 `input_batch` 与 `input_last_sequence`（`:442-444`），对应输入的真实 Journal Boundary。
- 独立 marker/输入探针解码结果：marker batch=1、record seq=1；第一个 TxInput batch=2、record seq=2、payload `event_seq=1`；Decision batch=3。证明业务序号与 Journal 序号分离且关联正确（`evidence-local/2026-12-07-m1d-r2b2a-final/marker-probe.log`）。

### ACK 边界细节

- `covers` 使用 writer identity + batch + last，不使用裸 sequence。
- Worker ACK 对同一 batch 要求 last 完全相等，否则 InvalidBoundary；旧 batch 返回 Stale（`journal_worker.cpp:329-349`）。
- Coordinator 对 Stale 仅在 `acknowledged_sequence >= boundary.last` 时放行；单生产者下该条件意味着输入已被持久前缀覆盖。Duplicate 仅在 Worker 的 last_ack 等于 last_durable 时产生，且身份/epoch 已校验。
- 未发现 ABA：Journal sequence 单调、batch 单调；本地 `next_batch_/produced_sequence_` 只由本 Owner 的 admission 结果推进。

## 3. 自死锁 / 等待 / Stop 交错

- `submit/initialize/shutdown` 由同一非递归 `Impl::mutex_` 串行；内部 `wait_durable/acknowledge/fault` **不再加锁**（旧实现的 initialize 自死锁已不存在）。
- 等待不持有 Worker state/admission/queue 锁；每轮 sleep 1ms 后重新 `snapshot`。Worker 不依赖 Coordinator mutex，无锁环。
- Worker Faulted/Stopped 使 `wait_durable` 立即返回对应错误并置 Faulted；durable/ACK 等待均有 deadline。
- `shutdown` 与 `submit` 竞争时会在 Coordinator mutex 上等待，直至等待超时（最多约 5s+5s+1s+5s），不会与 Worker 形成死锁；但会阻塞 `snapshot`（P2 响应性）。
- 无新增生产线程；仅复用 JournalWorker 的唯一写线程。

## 4. Step 后故障窗口 / fail-closed

- Step 至多一次：无重试循环；异常被捕获为 `StepError`（`:427-437`）。
- 输入 durable+ACK 后、Step 前：`post_ack_precheck` 若发现 Worker 已 Faulted/Stopped 则不 step。
- 若 Fault 恰好发生在 post-ACK 检查之后、step 之前：输入已有 durable+ACK 证据，step 仍满足 Write-Ahead；随后 Decision 写入失败即 Faulted，不重试 step（R2-B0 窗口 4/5 的设计行为）。
- Decision Admission/编码/Durable/ACK 任一失败：状态 Faulted，返回 step_result/decision，`decision_durable=false`；不伪造 durable，不继续新输入，不回滚 CoreState。
- StateDigest 编码/Admission/Durable/ACK 失败：Faulted，Decision 仍保留；不重试 step。
- 已执行 Step 的证据在 `step_result`、`decision`、`last_completed_event_seq`、`last_input_boundary` 中可见，不会返回“事件从未发生”。
- 已执行的 `StepResult`/Command/Order/Cancel IDs 由 Codec 原样编码；reservation ID 未被伪造（StepResult 中没有该字段，Codec 不编码）。

## 5. Marker / Config / Anchor

独立探针（fresh Debug 构建，包含解码 batch 1/2/3）：

```text
INIT=0 FIRST=0 STOP_OK=1 HEADER_OK=1
MARKER_BATCH=1 MARKER_RECORDS=1 MARKER_KIND=1 MARKER_SEQ=1
MARKER_INITIAL_EVENT_SEQ=1
MARKER_INITIAL_CRC_MATCH=1
MARKER_CONFIG_DIGEST_MATCH=1
MARKER_CONFIG_MATCH=1
INPUT_KIND=1 INPUT_ASSOCIATION=1 DECISION_BATCH=3
BATCH_ERRORS=0/0/0
```

- Marker 是 batch 1 的唯一首记录，schema=1，`initial_event_seq=1`，完整 canonical CoreConfig 与 marker 配置逐字节一致。
- `initial_canonical_crc32` 与 fresh `CoreLoop(config).canonical_state()` 的 CRC 一致；`config_digest` 与 `business_config_crc32(config)` 一致。
- initialize 在 marker durable 发布并 ACK 成功后才置 Ready（`:264-292`、`:342-350`）；不存在无 Marker 进入 Step 的生产路径（create_new 独占新建；无 Recovery 重开路径）。
- Marker 与业务 event_seq 不混用：marker 的 initial_event_seq=1，第一个 TxInput event_seq=1、record seq=2。
- 结构上满足 R2-B3 识别前置：batch 1 第一记录、稳定 type/schema、完整配置/初始 CRC/初始事件序号。R2-B3 的实际重放识别尚未实现，不能在本轮宣称已验证。

## 6. Coordinator 状态机与 Codec 一致性

- 状态：Uninitialized→Ready→(InputAdmitted→InputDurablePublished→InputAcknowledged→StepApplied→DecisionPending→DecisionDurable→Ready)/Faulted/Stopped。无 Paused；本阶段无 DispatchGate，未实现 Paused 属范围外。
- 初始化重复：返回 AlreadyProcessing（但会覆盖 `last_error_`，P3 诊断）。
- Admission 拒绝/QueueFull/Poisoned/Stopped/Timeout：映射为对应 CoordinatorError 并 Faulted。
- Step 异常、Decision/ Digest 失败：Faulted，后续 submit 返回最后错误。
- Stop/Join：`shutdown` 持 Coordinator mutex 调 Worker stop（join+close）；重复 stop 幂等。
- **P2 发现 1（状态机结果分类）**：clean shutdown 后 `state_=Stopped`，但 `last_error_` 仍为 None；`submit` 的 Stopped 分支直接返回 `last_error_`（`:355-356`、`:577-588`），因此 clean shutdown 后提交返回 `error=None, state=Stopped, event_seq=0, applied=false`。这不推进状态、不写 Journal、不 Step，但将拒绝误报为成功。若 stop 本身失败，也未写入 `last_error_`。独立探针输出：
  `SHUTDOWN init=0 first_error=0 stop_ok=1 after_error=0 after_state=9 after_seq=0 after_applied=0`。
- Codec：R2-B1 已 PASS（16 事件、4 记录、Config/Anchor、严格拒绝）；本轮 Business Codec 20/20。Coordinator 对任意 BusinessEvent 统一 `encode_business_input`，不按事件类型过滤；Reject/Blocked/NotImplemented 也会先写 TxInput，再写 StepResult Decision。

## 7. Decision / Digest 事实

- 正常路径：Decision 编码/admit/durable/ACK 后 `decision_durable=true`；Decision 与 Input 通过 event_seq + input_batch + input_last_sequence 关联；测试 `decision_payload_round_trip`、`input_precedes_decision_boundary` PASS。
- StateDigest（opt-in）：通过 event_seq、canonical CRC/size、config digest、trading_day、anchor_epoch；CRC 与 canonical_state 一致；测试 PASS。
- **P2 发现 2（Digest 失败时的事实误报）**：当 Decision 已 durable+ACK、随后 StateDigest 失败时，`:494-506`、`:521-530` 的 `make_result` 未传入 `decision_durable=true`，返回 `decision_durable=false`；而 `snapshot().last_decision_boundary` 已存在。独立探针：
  `DIGEST_FAILURE error=10 state=8 decision=1 decision_durable=0 digest=1 digest_durable=0 snap_decision_boundary=1 snap_digest_boundary=0 completed=1`。
  这是 false negative，不伪造 durable、不重试 Step；但结果字段与持久化事实不一致。
- StateDigest `core_sequence = step_result.core_sequence`（`:486`）。非 critical Reject/OutOfOrderTime 的 StepResult.core_sequence 为 0，而 CoreLoop 内部 `sequence_` 未推进；该字段是“本步 command 序号”还是“累计 core sequence”在契约中未明确。CRC 仍覆盖 canonical state，故不构成安全缺陷；列为 P3，R2-B3 必须先定语义。

## 8. 资源、并发与生命周期

- Coordinator 只复用 Worker 有界 Admission；未新增线程/无界缓存；不越过 queue/capacity/wire/memory 预算。
- Fault close-first、Faulted 后允许 in-flight=1 的过渡、complete 后归零、queued residue 保留、stop/join、close 次数、exception_ptr 保留：C3 Worker 70/70、E2 15/15、E3+E4 13/13、death 2/2；原/新 fault/token 测试各 100/100。
- Snapshot 与 ACK 锁序：snapshot 复制状态后取 admission 诊断；ACK 只取 state；Worker complete 先释放 admission 再取 state，无锁反序。
- P2：Coordinator 在 submit 的等待期间持 `Impl::mutex_`，`snapshot`/`shutdown` 可能被阻塞至多约 11s；不是死锁，但不适合高频监控/快速中止。
- P2：Admission/Worker snapshot 的 `std::string`/boundary 拷贝在 OOM 时可抛异常，Coordinator 对该异常没有统一 fault 包装；会留下非 Ready 且非 Faulted 的状态（不 Step、不伪造 durable）。属低概率资源故障路径。

## 9. 是否具备发送能力

**否。** 对 Coordinator 源码/头文件检索 `send/Send/dispatch/Dispatch/gate/Gate/socket/CTP/place` 无匹配；无 DispatchGate、无真实 CTP、无外部发送调用。Journaling 之外无副作用。

## 10. 独立执行结果（本轮全新构建）

构建目录全部为临时新目录，未复用旧日志：

| 配置 | CTest | 聚合 | 备注 |
|---|---|---|---|
| Debug | **649/649 PASS** | 647 / 0 / 97,643 | exit 0 |
| Release | **649/649 PASS** | 647 / 0 / 97,651 | exit 0 |
| MSVC ASan | **649/649 PASS** | 647 / 0 / 97,647 | stderr 0；无 AddressSanitizer marker |

专项（fresh Debug）：Coordinator **37/37**、Business Codec **20/20**、R1 Scanner **26/26**、C3 Worker **70/70**、E2 **15/15**、E3+E4 **13/13**、Admission+Queue/Wake **26/26**、C2 **28/28**、C1 **65/65**、Worker death/lifecycle **2/2**。

Fault/Token 复核：原测试 + 新确定性测试各 **100/100 PASS，0 fail**（`fault-token-repeat-100.log`）。

`/W4 /WX`：三种配置编译日志 `warning C`/`error C`/`error LNK` 均为 0；仅 MSB8029（Temp 构建目录）等环境警告。

证据：`project03/evidence-local/2026-12-07-m1d-r2b2a-final/`（build/ctest/aggregate、probe、hash、git 状态）。

## 11. 缺陷分级

- **P0：无。** 未 Durable 输入进入 Step、错 identity/epoch 放行、自动重发、未授权发送均未发现。
- **P1：无。** 未发现 Decision 失败后继续 Step、重复 Step、sequence/event_seq 混淆、永久自死锁、Worker fault 吞掉、预算突破。
- **P2**：
  1. Clean shutdown 后 `submit` 返回 `error=None`（state=Stopped/event_seq=0/applied=false）；拒绝未以错误表达。见 `journal_coordinator.cpp:355-356`、`:577-588`；独立探针复现。
  2. Decision 已 durable+ACK、StateDigest 失败时，`StepExecutionResult.decision_durable=false` 与 `snapshot.last_decision_boundary` 矛盾（false negative）。见 `:494-506`、`:521-530`；独立探针复现。
  3. OOM 异常可从 admission/snapshot 拷贝逃逸，Coordinator 未统一 Faulted（低概率资源路径）。
  4. Coordinator 等待期间阻塞 `snapshot/shutdown`（有界，约 11s）。
- **P3**：
  - StateDigest `core_sequence` 语义未明确（本步序号 vs 累计序号）；R2-B3 需定义。
  - Marker test 仅扫描 clean 前缀，不验证 marker 内容；本轮用独立探针补证，永久回归测试缺失。
  - Coordinator 测试未覆盖 CancelReport/OrderTimeout/ObserveSettlement/RequestFutureOperation 的具体 Step 语义（Codec 16 事件已覆盖）。
  - `run_id`/writer epoch 固定 1；StateDigest 默认关闭；`InvalidLogicalTime`/`StepFailed` 等枚举未使用；double initialize 覆盖 last_error。
  - 无 TSan；crash-window 测试仍是模拟而非真实进程崩溃。

## 12. 逐项回答

1. **TxInput Durable/ACK 严格先于 Step？** 是。等待完整 boundary durable，再 ACK，再 post-ACK 检查，最后 step；无前置路径。
2. **Boundary 与本次 event_seq 准确关联？** 是。输入使用完整 boundary（writer/batch/last）；Decision 保存 input_batch/input_last_sequence；event_seq 与 Journal record seq 分离；marker/输入独立解码探针 PASS。
3. **自死锁/ABA/裸序号误判？** 无。内部等待不重入 Coordinator mutex；无 Worker 依赖锁；Boundary 非裸序号；无 ABA。
4. **Step 后失败严格 fail-closed？** 是。无 Step 重试，Faulted 后拒绝新输入，Decision/Digest 不伪造 durable；P2-2 仅是结果字段 false negative。
5. **Marker 满足恢复前置？** 是（结构性）。batch1 首记录、完整 config、initial CRC、event_seq、durable+ACK；缺失/损坏无生产 Step 路径。R2-B3 实际识别未实现。
6. **Decision/Digest 事实正确？** 持久化事实正确；P2-2 在 digest 失败路径将已 durable 的 Decision 报为未 durable；StateDigest core_sequence 语义 P3。
7. **Coordinator 有发送能力？** 否。
8. **资源/生命周期正确？** 是；C3 专项与 100× 故障窗口通过；P2-3/P2-4 为资源异常与等待响应性。
9. **Debug/Release/ASan？** 649/649、649/649、649/649；聚合见 §10；无 ASan marker。
10. **P0/P1？** 无。P2 两项结果分类缺陷及两项健壮性/响应性问题。
11. **建议正式封板？** **建议 PASS/具备封板条件**；P2-1/P2-2 应在生产接线前修复并补回归测试（不改变 Write-Ahead 结论）。
12. **具备进入 R2-B3 设计条件？** **具备**，但 B3 设计必须先定义 StateDigest `core_sequence` 语义，并以 Journal boundary/文件事实而非 Coordinator 结果标志作为恢复依据。

## 结论

**PASS**（R2-B2A 具备正式封板条件；不自行宣布封板，不进入 R2-B3/B4）。
