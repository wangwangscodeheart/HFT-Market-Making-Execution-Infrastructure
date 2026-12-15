# M1C Adapter Ingress Sequence 与消息缺口检测

日期：2026-12-04（Asia/Tokyo）。范围：`LocalAdapterSession` 的 adapter ingress seq、消息连续性、缺口记录和故障传播；不进入 M1D，不接入 CTP，不修改 CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1 或 ADR。

## 1. 源码事实与作用范围

实现前的实际消息流：

| 通道 | 生产者 | 消费者 | 原状态 |
|---|---|---|---|
| `commands_` / `cancels_` / `fills_` | owner | worker | 有界 FIFO；无 adapter ingress seq |
| `reports_`（`LocalCriticalInbox<LocalAdapterOutcome>`） | worker | owner | 有界 FIFO；满时关闭 gate `ReportLoss`；无 seq/session |
| `BusinessEvent` → Core | owner | CoreLoop | `StepResult.ingress_sequence` 是 Core 处理尝试序号 |
| LocalSim 回报 | worker | owner | `SimReply.revision` 是 venue revision，不是投递序号 |

因此新增的序号只覆盖：

> **每个 `LocalAdapterSession` 来源会话内，worker → owner 的每个 `LocalAdapterOutcome` 投递尝试。**

不覆盖 owner → worker 的 commands/cancels/fills，也不冒充 Core attempt sequence、LocalSim revision 或交易所/CTP 序号。

## 2. 序号语义

`AdapterSessionId = {core.instance, session_generation}`。`session_generation` 默认 1；0 被构造拒绝；新 Session 必须显式提供新 generation，不自动重连、不自动递增。

分类严格按批准规则：

| 条件 | 结果 | 处理 |
|---|---|---|
| `seq == expected` | `Accepted` | 应用该 Outcome，expected++ |
| `seq == last_accepted` | `ImmediateDuplicate` | 不应用，关闭 Gate |
| `seq < expected`（非 immediate） | `StaleOrDuplicate` | 不应用，关闭 Gate |
| `seq > expected` | `Gap` | 记录首失区间，不应用，关闭 Gate |
| `seq == 0` | `InvalidSequence` | 不应用，关闭 Gate |
| 超过 `uint64_t` 上限 | `CounterExhausted` | 不 wrap、不产生 seq 0，关闭 Gate |

所有非 Accepted 都是传输完整性故障，不走普通业务拒绝；已报告的业务重复成交仍由既有 `ExecutionLedger` 经济去重处理。

## 3. 投递与消费

- worker 在调用 `reports_.try_deliver()` **之前**分配并写入 seq；
- 成功或失败都消耗 seq；
- `Full` 时停止后续 Outcome 投递，记录 `delivery_stopped`，保留精确的首个未成功投递序号；
- `Closed` 只有在 `finish()`/正常析构的 `normal_shutdown_` 语义下按正常结束处理；异常关闭关闭 `ReportLoss`；
- `LocalCriticalInbox::try_deliver()` 只在 `Full` 时关闭 `ReportLoss`，不再把 `Closed` 一律当作报告丢失；
- owner 通过 checked `receive()` 消费；`receive()`、`process_reports()`、`pump()` 都不存在绕过 seq 校验的公开应用路径；
- 缺口/重复/乱序/错误会话的 Outcome 不进入 Core；
- `pump()` 返回 `LocalPumpResult.ingress_fault`，同时 `sync_faults()` 把既有 gate `ReportLoss` / `CounterExhausted` 和 `lossGeneration` 写入 Core；
- 细粒度 `LocalIngressFault` 保留在 Adapter 层，不新增 Core 字段。

## 4. 缺口记录

`LocalIngressFault` 保留首个故障的完整证据：

- kind、source session；
- expected/observed sequence；
- first/last missing sequence；
- missing count；
- fault count；
- first/last observed LogicalTime；
- range_known、delivery_stopped。

后续故障只更新饱和 `fault_count` 和最后观察时间，不覆盖首个故障。`missing_count` 使用饱和加法；gap 的 first/last 计算不产生下溢或回绕；序号本身不复用 0。

## 5. 测试

新增 19 个测试：

- 10 个 `INGRESS_` tracker 测试：正常、单缺、多缺、立即重复、stale/out-of-order、0 与错误会话、新会话、接近上限、投递失败首失、首故障不可变。
- 9 个 Adapter 集成测试：正常 checked receive、Full 首失与 Core 故障传播、新 generation、并发生产/finish、重复 Outcome、错误来源会话、stale Outcome、CounterExhausted、generation=0 拒绝。

另有此前 `WORKER_LIFECYCLE_destructor_fail_stop` death test 继续运行。

测试关键断言：

- `Full` 后首个缺失 seq 精确为第一个未投递 seq；
- `delivery_stopped`、gate 关闭和 Core `ConflictHalted` 同时出现；
- 缺口 Outcome 不应用，订单预占不释放；
- `CounterExhausted` 不使用 `ReportLoss`，Core reasons 为 `CounterExhausted`，lossGeneration 为 0；
- 新 Session 从 seq 1 开始；
- 重复/乱序/错误会话不进入 Core；
- 并发 submit/finish 无死锁，已接受序列连续。

最终结果：

| 验证 | 结果 |
|---|---|
| Debug CTest | **367/367**；366 unit / 94,156 检查 / 0 失败；death test PASS |
| Release CTest | **367/367**；366 unit / 94,156 检查 / 0 失败；death test PASS |
| MSVC ASan CTest | **367/367**；366 unit / 94,156 检查；death test PASS；stderr 空 |
| 失败回归 | 功能缺失无法在不存在的 API 上制造 runtime red；记录为 feature-absence gap；未伪造红灯 |
| 并发 | 8 个并发 submit 与 finish 交错，序列连续、无残留 worker |

## 6. 源码差异

| 文件 | 变化 |
|---|---|
| `include/p03/local_adapter_session.hpp` | seq/session/fault/snapshot/checked receive 类型；Outcome envelope；`session_generation`；tracker；测试 friend |
| `src/local_adapter_session.cpp` | worker 分配 seq；Full 停止；owner 校验；缺口记录；finish/pump 传播；CounterExhausted 处理 |
| `include/p03/local_critical_inbox.hpp` | 仅 `Full` 触发 `ReportLoss`；`Closed` 交由 adapter 的关闭语义处理 |
| `tests/local_ingress_tests.cpp` | 新增 tracker 语义测试 |
| `tests/local_adapter_tests.cpp` | checked receive 更新；9 个 adapter 集成测试；pump 期望更新为 ingress fault |
| `project03/CMakeLists.txt` | 注册新测试文件；保留此前 death test |
| `docs/M1C_INGRESS_SEQUENCE_2026-12-04.md` | 本报告 |

未修改：CoreLoop、LocalDispatchGate 契约、OMS、RiskEngine、FundsLedger、V1.1、ADR。

## 7. 已知限制

1. `first_observed_at`/`last_observed_at` 是 owner 观察时间；交付失败的首失 seq 是精确的，但精确 producer 失败时刻未跨线程记录。若要求真实 callback 时间范围，需要在未来接入层记录 receiveMonoNs 或使用受控失败路径同步。
2. Core 只收到既有 `ReportLoss`/`CounterExhausted`/`lossGeneration` 聚合；首失序号、来源会话和时间范围留在 Adapter 快照，未持久化。
3. TSan 未执行：环境没有 clang++/g++/clang/clang-cl，WSL 无发行版，MSVC 不提供 TSan；ASan 不替代 TSan。
4. 没有真实 reports 队列正常关闭路径；异常 Closed 处理已实现但缺少专门 death/injection 测试。
5. `LocalAdapterTestPeer` 是测试专用 friend，不参与生产行为；如果评审不接受该测试缝，可改为独立测试构建钩子。
6. 没有 M1D Journal 持久化；缺口证据只在进程内。
7. 未覆盖真实 CTP、WebBridge、四上下文或跨进程会话。

## 8. Git 与停止点

- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- V1.1、ADR001–ADR010：未修改
- 未提交、未 push
- 证据：`evidence-local/2026-12-04-m1c-ingress/`，含 Debug/Release/ASan 日志、toolchain、run status、TSan 可用性、回归状态和 checksums

本轮完成 Adapter Ingress Sequence 与消息缺口检测，暂停等待整体验收。
