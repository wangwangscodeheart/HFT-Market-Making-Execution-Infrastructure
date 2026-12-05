# M1D Phase C C3-B / B2 Report: Admission Final Verification

日期：2026-12-05（Asia/Tokyo）。本轮完成 C3-B/B2：Admission 异常安全、QueueFull/Stop 交错、Completion token、资源有界性与 Debug/Release/ASan 回归。未启动 Writer 线程，未实现 durable/ACK 跨线程、stop/drain/join 或 C3-C/D/E。未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds 未修改。
- C1/C2 成果保留。

## 2. 新增/修改

- `include/p03/journal_admission.hpp`
- `src/journal_admission.cpp`
- `tests/journal_admission_tests.cpp`
- `CMakeLists.txt`
- B2 增加 `JournalQueuedBatch::token`、in-flight token 表、double/forged completion 拒绝、close/admission latch 测试。

## 3. Admission 线性化点

`JournalAdmissionQueue::admit` 在单一 admission mutex 内：

1. 检查 Poisoned/CounterExhausted/Closed。
2. 校验 writer identity、`validate_journal_batch`、`journal_batch_boundary`。
3. 校验 `batch.batch == next_batch`、`previous_last == produced`。
4. 计算 wire/memory，检查 pending/queue/双预算。
5. 预留 produced/next、token、queued 预算，再调用 `BoundedQueue::try_push`。
6. push 成功：条目可见且 boundary 已发布；push 失败：回滚全部状态并返回原 Batch。

失败路径不发布 boundary；QueueFull/Capacity/Stopped 不 poison；Invalid/Wrong/Sequence poison。

## 4. Batch 所有权与 Completion token

- `admit` 成功：Queue owns `JournalQueuedBatch`；调用方不得再修改。
- 失败：result `rejected` owns 完整 Batch；QueueFull/Capacity `retryable=true`。
- 每条 admitted Batch 获得唯一 64-bit token；`try_take` 进入 in-flight 并登记 token。
- `complete` 只按 token 查找 in-flight；使用登记的 wire/memory 释放，不信任调用方伪造尺寸。
- double complete / forged token：返回 false，不释放其他任务预算，fail-closed poison。
- 多个 in-flight 可乱序 complete；预算正确归零。
- close 后 in-flight 仍计费，直到 complete；已接受 queue 条目仍可 drain。

## 5. QueueFull / Stop 交错

- Admission 先成功 → close：已接受条目保留可 drain，新 admission Stopped。
- Close 先 → admission：Stopped，produced/next 不变，原 Batch 完整。
- Latch 并发 close/admit（8 次）：结果只能是 Accepted 或 Stopped；无 boundary/queue 不一致、无死锁。
- 重复 close 幂等。
- B1 的 QueueFull + 出队后同 batch 重试测试继续通过：无编号空洞、无重复任务。

## 6. 资源预算与有界性

- `queue_capacity` 1..65536；`max_pending_batches = queue_capacity + 1`。
- wire 大小按 Header+Records+Trailer checked 计算；memory 计入对象、record vector capacity、payload capacity。
- queued + in-flight 共同受 wire/memory 预算约束；`try_take` 仅分类，不释放总预算；`complete` 只释放已验证 token 的实际预算。
- `in_flight_` 固定 reserve 到 max pending；另有固定 queue slot/overhead。
- 不使用无界备用队列/retry buffer。
- `try_push` 在 Full/Closed 时在移动前返回；QueueFull 原 Batch 完整测试通过。当前 BoundedQueue 的移动为 noexcept，未发现移动后抛异常窗口；`try_push` 异常路径由 catch 回滚，但标准路径无分配。
- vector capacity 已纳入 memory 预算；B2 测试证明大 capacity 会触发 CapacityExceeded。

## 7. 异常与非法输入

- invalid batch/wrong writer/sequence gap：Poisoned，不发布 boundary；这是 fail-closed 契约。
- QueueFull/Capacity/Stopped：普通 admission 拒绝，不 poison，不改变已有 durable/boundary。
- CounterExhausted：BatchNo/sequence 最大值接受最后一项后拒绝后续，不回绕。
- allocation failure / try_push 抛出：回滚预算/produced/next，Poisoned；B1/B2 没有可达的正常分配点，未引入人为异常入口。
- 预算算术使用 checked 加法/乘法；实际格式 limits 使 wire 溢出不可达，memory capacity 溢出路径保留防御。

## 8. 与 C2 Writer 边界

Admission 不写文件、不 Flush、不 ACK、不修改 C2 JournalWriter；不启动线程、不建立 durable completion 或发送资格。当前 produced 仅为未来异步通道的 admission boundary。

## 9. 测试结果

| 验证 | 结果 |
|---|---|
| Admission 专项 | **16/16** |
| M1C Queue 回归 | **7/7** |
| C2-C 回归 | **50/50** |
| C1 file-related | **40/40** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **496/496** |
| Debug aggregate | 495 cases / 0 failed / 95,155 assertions |
| Release 全量 CTest | **496/496** |
| Release aggregate | 495 cases / 0 failed / 95,159 assertions |
| MSVC ASan 全量 CTest | **496/496**；exit 0；38.16s；stderr 0 字节；无 ASan marker |

Debug/Release assertion 数差异来自 latch 交错测试的 Accepted/Stopped 分支不同，测试数量一致。ASan 使用当前进程临时 PATH；TSan 未执行。

## 10. 剩余风险

- 尚无真实 Writer 线程、durable 发布、Owner ACK 桥接、stop/drain/final sync/join。
- 并发只验证 admission/close 的受控交错；未验证完整 Worker 线程/停止/队列并发。
- TSan 未执行；ASan/Release 不能替代数据竞争验证。
- completion token 由单消费者正确调用 complete；double/forged 已 fail-closed，但不能消除调用方完全跳过 complete 的 in-flight 计费。
- `JournalAdmissionTestPeer` 为 P03_TESTING 测试种子，仅用于 max boundary；生产 target 不含 friend。
- 真实掉电/ACK 持久化仍属后续阶段。

## 11. Git 与证据

- HEAD 不变；C3-B/B2 source/test/CMake 未提交。
- `git diff --check` 干净；受保护架构文件无 diff。
- 报告：`project03/docs/M1D_PHASE_C_C3B_REPORT.md`
- 证据：`project03/evidence-local/2026-12-05-m1d-c3b-b2/`

**C3-B/B2 结论：PASS（具备 C3-B 最终独立验收条件）**。不等于 C3-B 已正式独立验收，不自动进入 C3-C。
