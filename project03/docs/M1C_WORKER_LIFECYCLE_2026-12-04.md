# M1C Worker 异常传播与生命周期收口

> 自动 death test 补充验收见 `M1C_WORKER_LIFECYCLE_ACCEPTANCE_2026-12-04.md`；最终 CTest 为 348（347 unit + 1 death test）。

日期：2026-12-04（Asia/Tokyo）。范围：`LocalAdapterSession` worker 异常、`finish()`、join、析构和队列关闭；不修改 CoreLoop、LocalDispatchGate 契约、V1.1、ADR，不进入 adapterIngressSeq 或其他 M1C 模块。

## 1. 约束复核

- V1.1：CoreLoop 单写者、业务状态与外部执行状态分离、受限 Kill/EmergencyCancel、持久化发送约束均未改变。
- ADR004～ADR006：本地模拟、授权/提交边界和持久化前缀语义未改；本轮没有把 `local.adapter.memory` 伪装成持久化门闩。
- ADR008：EmergencyCancel 契约未改；本轮没有新增撤单授权路径。
- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`；`origin/main` 同一 commit。
- 未修改：`project03/docs/architecture/V1.1-approved.md`、ADR001–ADR010、CoreLoop、LocalDispatchGate 契约。
- 未提交、未 push。

## 2. 失败复现（修复前）

回归用例：`ADAPTER_worker_exception_propagates_and_repeated_finish_keeps_same_failure`

注入方式：`LocalAdapterSession` 构造时接受 `peer.model_epoch=0`，worker 构造 `LocalSimVenue` 时抛出 `std::invalid_argument`。这是 worker 内部异常，不是业务拒绝。

修复前实际结果：

```text
FAIL ADAPTER_worker_exception_propagates_and_repeated_finish_keeps_same_failure local adapter start once before finish
RESULT cases=1 failed=1 assertions=4
```

根因：

1. 第一次 `finish()` 通过 `worker_.get()` 取到并重新抛出异常，但没有保留 `std::exception_ptr`。
2. `std::future::get()` 之后 future 失效；第二次 `finish()` 把“无效 future”当作“尚未启动”，调用 `start()`。
3. `start()` 因 `closed_` 已置位而抛出另一个 `std::logic_error`，覆盖了原 worker 失败。
4. 析构函数的 `catch(...) {}` 会在 owner 未调用 `finish()` 时静默丢弃 worker 异常。

首次修复前失败证据：`evidence-local/2026-12-04-m1c-worker-lifecycle/pre-fix-failure.txt`。

## 3. 最小修复

修改 `project03/include/p03/local_adapter_session.hpp` 和 `project03/src/local_adapter_session.cpp`：

- 增加 `std::exception_ptr worker_failure_`，保留 worker 原始异常。
- 增加 `bool worker_failure_reported_`，区分已由 `finish()` 报告的失败和仅在析构时发现的失败。
- `finish()`：
  - 成功完成后重复调用返回同一个 `final_` 查询，保持幂等。
  - worker 失败后第一次调用保存并重抛原始异常。
  - 后续调用重抛同一 `exception_ptr`，不再调用 `start()`，不再用生命周期错误覆盖 worker 失败。
  - 失败路径关闭 gate 为 `ReportLoss`，关闭输入队列并唤醒 worker，然后 join。
  - 正常路径 join 后关闭 gate 为 `Kill`。
- 析构：
  - 关闭 gate/commands/cancels/fills/wake，等待 worker 退出并 join。
  - 若 owner 从未调用 `finish()` 且存在未报告的 worker 失败，析构不能抛出，因此先完成关闭/join，再 `std::terminate()`，不静默吞掉异常。
  - 已经由 `finish()` 报告的失败不会在析构时二次终止。
  - `LocalRuntimeRunner` 若在 worker 失败后未调用 `RuntimeFinish` 即析构，同样进入该 fail-stop 路径。
- `work()` 仍只做已有行为：捕获异常、将 gate 关闭为 `ReportLoss`、重抛原始异常。
- 没有改变 CoreLoop、DispatchGate 契约或业务 `Error` 语义。

## 4. 异常分类

| 情况 | 表示 | 本轮行为 |
|---|---|---|
| worker 内部 C++ 异常 | `std::exception_ptr`，由 `finish()` 重抛 | 保留原始类型；gate 关闭为 `ReportLoss`；不伪造业务 `Error` |
| 业务拒绝 | `StepResult.error` / `LocalDispatchSubmission.dispatch` | 不经过 worker 异常路径；不改变现有业务语义 |
| 队列关闭 | `QueueResult::Closed` / 正常 `finish()` | 关闭输入、排空、join；不是异常 |
| 运行时故障 | gate reasons/latch/loss，经 `sync_faults` 写入 `LocalRuntimeFault` | worker 异常会关闭 gate；核心故障仍需显式 `sync_faults`，不由异常路径直接改 Core |
| 未观察的析构失败 | worker 失败且未调用 `finish()` | 完成关闭/join 后 `std::terminate()`，fail-stop |

## 5. 测试

新增用例：

- `ADAPTER_worker_exception_propagates_and_repeated_finish_keeps_same_failure`
  - 第一次 `finish()` 重抛 `std::invalid_argument`。
  - 重复 `finish()` 重抛同一失败，不启动新 worker。
  - gate 关闭且 quiesced，wake 关闭。
  - `sync_faults` 仍能把 `ReportLoss` 记录为有序核心运行时故障。
  - 失败后 `start()` 被拒绝。
- `ADAPTER_finish_is_idempotent_and_destructor_releases_core_lease`
  - 正常 `finish()` 重复调用返回同一查询。
  - 正常析构 join 并释放 CoreLease；随后新 session 可以 attach。
  - 覆盖正常关闭、队列/wake 关闭和 join 生命周期。

既有覆盖继续通过：Queue 关闭/排空、Kill、报告丢失、心跳、adapter 容量、foreign owner、CoreLease 失败等。

最终结果：

| 配置 | 结果 |
|---|---|
| Debug | 347/347 CTest；347 例 / 93,941 检查 / 0 失败 |
| Release | 347/347 CTest；347 例 / 93,941 检查 / 0 失败 |
| MSVC ASan | 347/347；93,941 检查；stderr 空；无 ASan 报告 |

新增两个用例使总用例从 345 增至 347；检查数从 93,924 增至 93,941。

另有手动 fail-stop probe：worker 失败后不调用 `finish()` 直接析构，进程以 `0xC0000409` fail-fast 退出，标准输出/错误为空；见 `destructor-unobserved.txt`。这是 one-off 验证，不是 CTest death test。

## 6. TSan

已检查环境：

- `clang++`、`g++`、`clang`、`clang-cl` 均不存在。
- LLVM 目录仅有 `clang-format.exe` 和 `clang-tidy.exe`，没有编译器驱动。
- WSL 存在但未安装 Linux 发行版。
- MSVC 不提供 ThreadSanitizer。

因此 **TSan 本轮未执行**，也没有 TSan 结论。ASan 结果明确不能替代 TSan。记录见 `evidence-local/2026-12-04-m1c-worker-lifecycle/tsan-availability.txt`。

## 7. 剩余风险

1. `LocalAdapterSession` 尚未同步校验 `peer.model_epoch`、`peer.max_orders/max_trades/max_cancels` 等 LocalSim 构造约束；无效 peer 会以 worker 异常形式出现。本轮修复了传播，未扩大为输入契约变更。
2. 未观察失败时的析构采用 `std::terminate()` fail-stop；本轮有手动 one-off probe，但没有 CTest death test，仍需评审确认该行为符合运行时策略。
3. 未执行 TSan，worker 与 owner 的完整并发交错仍缺竞争验证。
4. `finish()` 仍要求 owner 线程；跨线程关闭语义未扩展。
5. adapterIngressSeq、首个丢失区间、关键收件箱完整故障语义不在本轮范围。
6. 未接入真实 CTP、JournalWriter、WebBridge 或四上下文运行时。

## 8. 证据与停止点

- 修复前失败：`evidence-local/2026-12-04-m1c-worker-lifecycle/pre-fix-failure.txt`
- 聚焦测试：`evidence-local/2026-12-04-m1c-worker-lifecycle/post-fix-focused.txt`
- Debug/Release 日志：`debug-*`、`release-*`
- ASan 全量：`evidence-local/2026-12-04-m1c-worker-lifecycle/asan-full.stdout`
- 未观察析构失败 probe：`evidence-local/2026-12-04-m1c-worker-lifecycle/destructor-unobserved.txt`
- TSan 限制：`tsan-availability.txt`
- Checksums：`evidence-local/2026-12-04-m1c-worker-lifecycle/checksums.sha256`
- 修改：`include/p03/local_adapter_session.hpp`、`src/local_adapter_session.cpp`、`tests/local_adapter_tests.cpp`。未改 CMake 生产语义；CMake 仍只有性能诊断目标的两批改动。

本轮到此暂停，等待审查。未提交、未 push。
