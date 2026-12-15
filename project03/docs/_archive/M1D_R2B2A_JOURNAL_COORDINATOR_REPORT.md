# M1D-R2-B2A · JournalCoordinator 最小生产接线与 Write-Ahead 编排报告

日期：2026-12-07。范围：仅接管并完成 R2-B2A；未实现 Replay Engine、RecoveryCertificate、JournaledDispatchGate、真实 CTP 发送；未进入 R2-B3/B4；未 commit/push/reset/clean。

## 1. 本轮确认的真实 Git 状态

- 仓库：`D:\HFT Market Making & Execution Infrastructure`；分支 `main`；HEAD = `104fb5e6c00234ef8901235a72896035804a2c77`。
- 交接报告中的 `e8da077…` 是 HEAD 的父提交，不是当前 HEAD；当前 HEAD 为 `104fb5e…`（C3-D/E、R1、R2-B1 验收提交）。
- `git status --short`：
  - `M project03/CMakeLists.txt`
  - `?? project03/include/p03/journal_coordinator.hpp`
  - `?? project03/src/journal_coordinator.cpp`
  - `?? project03/tests/journal_coordinator_tests.cpp`
  - `?? project03/tests/test_header_compile.cpp`（上一会话遗留的独立头文件编译探针，未被 CMake 注册，本轮未使用、未删除）
  - `?? .idea/`（接管时已存在）
- `git diff --stat`：仅 `project03/CMakeLists.txt`，`3 insertions / 3 deletions`（persistence 库、persistence_test 库、p03_tests 源列表各加 `journal_coordinator`）。
- `git diff --cached --stat`：空，无暂存内容。
- 已封板 C1/C2/C3、R1、R2-B1 源码均无修改；`journal_worker_tests.cpp` 等已封板测试未被修改（`git status` 可证）。

证据：`project03/evidence-local/2026-12-07-m1d-r2b2a/git-{status,diff-stat,head}.txt`。

## 2. 接管时已有修改及其完整性

接管时磁盘上已有 3 个 Coordinator 文件和测试，但处于“可编译、不可运行”的半成品状态，不是可验收实现：

- `journal_coordinator.hpp`：API/枚举/结果类型齐全；缺少 `<filesystem>`/`<memory>` 显式包含；`CoordinatorConfig` 未被构造函数使用。
- `journal_coordinator.cpp` 的实质性缺陷（均按契约重写）：
  1. `initialize()` 持有 `Impl::mutex_` 后调用 `wait_for_durable_boundary()`，后者再次锁同一非递归 mutex → **首次 initialize 即自死锁**。
  2. `impl_->worker_config_ = impl_->worker_config_;` 自赋值，admission writer/header 未初始化；`JournalWorker::create_new` 必然配置失败。
  3. 输入记录使用 `JournalSequence{event_seq}`；Journal 线格式要求记录序列 = `previous_last+1+i`，与业务 `event_seq` 无关 → admission `InvalidSequence`。
  4. RecoveryMarker 记录序列写成 0，而 batch 1 首条记录必须为 1。
  5. Decision/Digest 的 durable/ACK 失败被忽略，函数仍返回 `Ready/None` → 违反“Step 后写失败必须 fail-closed”。
  6. batch 号/前驱序列未与 Admission 的 `next_batch`/`produced_sequence` 同步。
  7. `wait_for_decision_durable`/`wait_for_state_digest_durable` 只做一次“processed+1”猜测，语义不成立。
  8. 无 Step 异常处理、无 ACK 分类、无 identity/epoch 校验、无 post-ACK 再校验。
- 测试文件 `journal_coordinator_tests.cpp`：语法错误 + 多处违反 CoreLoop 前置条件的错误夹具（详见 §3/§4）。

结论：接管内容按“保留 API 与测试意图、重写实现、修正无效夹具”处理；没有覆盖或回退任何已封板源码。

## 3. 上一会话实际中断位置

真实第一条编译错误不是 `vcxproj`/编译选项问题，而是测试源码语法错误：

```
tests/journal_coordinator_tests.cpp(65,20): error C2146: 缺少“;”(在标识符“make_coordinator”的前面)
tests/journal_coordinator_tests.cpp(65,37): error C2059: 语法错误:“)”
tests/journal_coordinator_tests.cpp(65,39): error C2143: 缺少“;”(在“{”的前面)
tests/journal_coordinator_tests.cpp(65,39): error C2447: “{”: 缺少函数标题
```

根因：`struct TempDir { ... }` 在第 63 行缺少结尾分号。MSVC 把下一行的 `JournalCoordinator make_coordinator()` 误解析为声明，随后触发 `make_coordinator` 未定义、`check_a` 未初始化等 100 条级联错误（C1003 停止）。`p03_persistence` 能编译、`p03_tests` 不能，与目标注册、include 路径、宏、运行库、`/W4 /WX` 无关。

另发现 CTest 注册表残留了磁盘文件上不存在的旧用例名（`crash_window_6..13`、`fault_injection_admission_blocked`、`state_digest_when_require_enabled`、`reject_out_of_order_time` 等），说明上一会话曾存在更长的测试版本但未落盘/被中断替换。以本轮磁盘实际内容为准；重新 configure 后 CTest 已按现有 `TEST_CASE` 重建为 37 个 Coordinator 用例。

## 4. 编译问题根因及修复

- 根因 1（编译）：`TempDir` 缺分号。修复：补 `};`。
- 根因 2（运行/业务前置）：测试夹具 `Contract` 字段顺序错误。`Contract` 是 `{instrument, product, exchange, ...}` 且要求 product 为 `"RB"`；测试写成 `"rb"`，CoreLoop 构造即抛出 `explicit SHFE RB contract configuration required`。修复为 `{"rb2701","RB","SHFE",...}`，并放大测试 `max_mark_age`。
- 根因 3（业务合法性）：SubmitOrder 在无 mark 时必被 CoreLoop 判 `StaleMark`；原测试却断言 `applied/order`。修复：订单类用例先提交 `ReferenceMark`，事件序号逐项校正。
- 根因 4（不可实现的用例）：非 fixture 配置在 `CoreLoop` 构造时即抛 `invalid_argument`，Coordinator 无法以该配置存在；测试改为断言构造抛出，而不是断言 `initialize()` 返回 `InvalidConfig`。
- 根因 5（fixture 规则）：`LocalRuntimeFault` 仅允许 Simulator 模式；测试改用 `TradeEvidenceMode::Simulator`。`ObserveFunds` 的 Proven coverage 金额不得超过资源 margin；测试改为 0。
- 未修改 CMake 编译选项；未关闭 `/W4 /WX`、未禁用测试、未放宽断言。最终三种配置均为 0 条编译器警告。

## 5. Coordinator 的真实业务执行路径

初始化（`src/journal_coordinator.cpp:329-350`、`:264-292`）：

1. 拒绝重复 initialize；构造期由 CoreLoop 完成配置校验。
2. 派生确定性 `JournalIdentity{journal="p03.journal.<instance>", writer_epoch=1}`，写入 `JournalAdmissionConfig.header/writer`（若调用方提供合法 identity/header 则保留并校验一致）。
3. `JournalWorker::create_new` 创建唯一写线程。
4. 第 1 个 batch 的第 1 条记录写入 `RecoveryMarker`（完整 canonical CoreConfig、config CRC、初始 canonical CRC、initial_event_seq=1）。
5. 等待 marker boundary 被 **durable 发布**，再以 Owner 身份 ACK 精确 boundary，才进入 `Ready`。

单次业务（`submit`，`:354-540`）：

1. 单写者互斥；Faulted/Stopped 直接拒绝；未初始化返回 `NotInitialized`；提交前检查 worker 仍 Running、event_seq 未耗尽。
2. `BusinessInput{event, logical_time, event_seq}` → `encode_business_input`（15/16 事件由 Codec 覆盖；失败 fail-closed）。
3. TxInput 作为独立 batch 走 `JournalWorker::admit`（batch = admission 的 `next_batch`，previous_last = `produced_sequence`，record sequence = `produced_sequence+1`）。
4. 轮询 `snapshot().last_durable`，要求 writer 一致且 batch/sequence 覆盖该输入；超时 → `WaitDurableTimeout` + Faulted；worker Faulted/Stopped → 对应错误 + Faulted。
5. 用输入 boundary 精确构造 `JournalDurabilityAcknowledgement` 并 ACK；逐项分类 WrongIdentity/WrongEpoch/InvalidBoundary/FutureBoundary/NotDurable/Stale/Duplicate；`NotDurable/FutureBoundary` 在 `ack_wait_timeout` 内有界重试。ACK 成功后再次检查 worker Running 且 `last_acknowledged` 覆盖输入 boundary。
6. 仅此时调用 `CoreLoop::step(event, logical_time)`；异常 → `StepError` + Faulted（不写 Decision、不重跑 step）。
7. 构造 `BusinessDecision{event_seq, result, input_batch, input_last_sequence}`，编码、admit、等 durable、ACK；全部成功才置 `decision_durable`。
8. 可选的逐事件 StateDigest（`require_state_digest_per_step=true` 时）：canonical_state 的 size/CRC32、config digest、through_event_seq、core_sequence、day/anchor epoch；同样 admit→durable→ACK；失败 fail-closed。
9. 全部成功才恢复 `Ready`。

## 6. TxInput Durable/ACK 到 Step 的严格顺序

不变量与实现对应：

1. **TxInput 未 Durable 不 step**：`wait_durable(input_boundary, …)` 成功前不会到达 `core_.step`（`:399-428`）。
2. **ACK 未成功不 step**：`acknowledge(input_boundary, "input_ack")` 失败立即返回；ACK 后还执行 `post_ack_precheck`（worker 仍 Running 且 last_acknowledged 覆盖输入）（`:406-423`）。
3. **Boundary 明确覆盖当前事件**：输入是单记录 batch，boundary 由 admission 返回；Decision 记录 `input_batch`/`input_last_sequence`；专项测试断言 decision.previous_last == input.last 且 batch 严格递增（`JOURNAL_COORDINATOR_input_precedes_decision_boundary`）。
4. **Identity/WriterEpoch 匹配**：同一派生 identity 用于 header、每个 batch、ACK；worker admission 拒绝 WrongWriter；ACK 拒绝 WrongIdentity/WrongEpoch；durable 覆盖检查还要求 writer 相同。
5. **CoreLoop 纯确定性**：Coordinator 不把任何文件/线程操作放入 step；step 仍是唯一状态转移入口。
6. **单写者**：`submit`/`initialize`/`shutdown` 由同一个 `Impl::mutex_` 串行；文件写者只有 JournalWorker 线程。
7. **无新增线程/无界缓存**：只复用既有 Worker；Coordinator 不缓存业务事件或 Decision 历史，仅保存最近 boundary 与计数。
8. **Step 后 Decision 失败 fail-closed**：step 已执行后，Decision 编码/admit/durable/ACK 任一失败 → `Faulted`，返回对应错误 + 已执行的 `step_result`/`decision`，后续 `submit` 一律拒绝；不重试 step（专项故障注入测试验证）。
9. **Journal Fault 后不处理新输入**：submit 前置检查 + admit 失败 + durable/ACK 失败均进入 Faulted；无自动恢复。
10. **不自动发送/不打开 DispatchGate**：本阶段无任何发送或 gate 代码；DispatchGate 相关类型未引入。

## 7. Decision/Digest 持久化与故障处理

- Decision 每个输入一条，紧跟输入之后（可独立 batch），持久化并 ACK 后才返回 `decision_durable=true`。
- StateDigest 默认关闭（`CoordinatorConfig::require_state_digest_per_step=false`，避免每事件双倍写放大）；开启后每 step 一条，失败即 Faulted。
- 错误分类：
  - 编码：`EncodeInputFailed` / `EncodeDecisionFailed` / `StateDigestEncodeFailed`。
  - Admission：`Admission*` / `DecisionAdmission*` / `StateDigestAdmissionRejected`（QueueFull/Capacity/Poisoned/Stopped/Rejected）。
  - Durable：`WaitDurableTimeout` / `WaitDurableWorkerFaulted` / `WaitDurableWorkerStopped`。
  - ACK：WrongIdentity/WrongEpoch/InvalidBoundary/FutureBoundary/NotDurable/Stale/Failed。
  - Step：`StepError`（异常）。
- Step 之后任何写失败均不重跑 step；输入已持久，恢复时可重算（R2-B3 才实现重放）。
- 故障注入测试用 `after_take_hook` 在第 3 个 batch（Decision）抛异常，验证：错误非 None、状态 Faulted、decision 存在但 `decision_durable=false`、`last_completed_event_seq` 保持 1、后续 submit 的 event_seq=0 且不改变已完成序号。

## 8. 实测结果（最终源码）

| 配置 | 全量 CTest | 进程内聚合 | 证据 |
|---|---|---|---|
| Debug（VS 17 2022，`/W4 /WX`） | **648/648 PASS**，exit 0 | cases 646 / failed 0 / assertions 97,581 | `evidence-local/2026-12-07-m1d-r2b2a/debug-{build,ctest,aggregate}.log` |
| Release（`/W4 /WX`） | **648/648 PASS**，exit 0 | cases 646 / failed 0 / assertions 97,575 | `…/release-{build,ctest,aggregate}.log` |
| MSVC ASan（RelWithDebInfo，`/fsanitize=address /Zi`） | **648/648 PASS**，exit 0 | cases 646 / failed 0 / assertions 97,573；stderr 0 字节；无 ASan marker | `…/asan-{build,ctest,aggregate,aggregate.stderr}.log` |

- 专项（Debug）：Coordinator 37/37、Business Codec 20/20、R1 Scanner 26/26、Worker（含 death）69/69、Admission 16/16、Queue+Wake 10/10、C2 Durable/ACK 28/28、C1 JournalFile/Types/Format 65/65。
- `/W4 /WX`：三种配置编译日志中 `warning C`/`error C`/`error LNK` 均为 0。仅有构建环境类警告：MSB8029（构建目录位于 Temp）与 LNK4300（ASan 元数据使 `/INCREMENTAL` 被忽略），未关闭任何警告。
- ASan 运行依赖已确认：`clang_rt.asan_dynamic-x86_64.dll`；ASAN_OPTIONS=`abort_on_error=1`。
- TSan 未执行（当前 MSVC 无可用 TSan）。

## 9. 剩余问题

- **P0：无**。
- **P1（已封板 C3 测试的可复现竞态，非本轮引入）**：`JOURNAL_WORKER_e2_fault_with_queued_residue_stop_bounded` 在故障发布瞬间读取 admission 快照。`JournalWorker::fail_closed` 先发布 `Faulted`，随后才由 `complete_item()` 释放 in-flight token；测试在两者之间可能看到 `in_flight_batches==1`，断言抛异常后 `JournalWorker` 析构因“未观测的失败 stop”调用 `std::terminate`（exit 3），或在更慢调度下触发 5s/30s 等待。
  - 复现：单用例压力 100 次失败 10 次；另一轮 30 次失败 6 次；CTest `--repeat until-fail:20` 在第 15 次失败（3.17s，无输出）；ASan 全量曾出现 1 次 `0xc0000409`（9.52s）。`journal_worker_tests.cpp` 未修改，故为既有问题。
  - 建议（未实施，需 C3 所有者授权）：故障可见后先有界等待 `in_flight_batches==0`，或先 `stop()` 再断言 `stopped.snapshot`；不应放宽断言。
  - 影响：不改变 R2-B2A 代码结论，但会使全量矩阵偶发非 0 退出；本轮通过重跑获得每种配置的可复现绿色证据，并如实记录该竞态。
- **P2**：
  - `snapshot()` 在 submit 的 durable/ACK 等待期间被同一 mutex 阻塞；适合单 Owner 观测，不适合高频监控。
  - RecoveryMarker `run_id` 固定为 1（确定性占位，R2 不据此授权恢复）；跨进程 writer epoch 固定为 1。
  - StateDigest 默认关闭，仅显式配置时逐 step 写入。
  - `wait_for_decision_durable`/`wait_for_state_digest_durable` 只报告 Owner 已完成的事实，不自行轮询（Owner 在 submit 内同步等待）。
  - 未对 Admission 拒绝、Durable 超时做挂起注入（仅 Decision 写失败注入）；ACK 分类通过代码路径与既有 Worker ACK 测试覆盖。
- **P3**：
  - `tests/test_header_compile.cpp` 是未注册的遗留探针（且使用不存在的默认 CoreConfig 构造），本轮未使用、未删除。
  - `.idea/` 为接管前未跟踪目录，未处理。

## 10. 是否具备 R2-B2A 独立验收条件

**具备。** JournalCoordinator 的最小生产接线与 Write-Ahead 顺序已实现并通过三配置验证：输入编码→admission→durable boundary→Owner ACK→step→Decision（可选 StateDigest）的严格顺序成立；admission/durable/ACK/step/decision 故障均 fail-closed；无发送、无 DispatchGate、无 Replay/证书、无额外线程或无界缓存；已封板 C1/C2/C3 源码未修改。

前提说明：全量矩阵的唯一不确定性来自既有的 C3 Worker 测试竞态（P1），与本轮 R2-B2A 代码无因果关系；在 C3 所有者修复该测试同步假设前，全量 CTest 存在偶发非 0 退出风险，需要重跑或先修复该测试以获得稳定门禁。

**结论：R2-B2A 实现与专项/三配置验证 PASS；不自动进入 R2-B3/B4。**
