# M1D Phase C C3 Implementation Plan

日期：2026-12-05。本计划基于 `M1D_PHASE_C_C3_ARCHITECTURE.md`；本轮只做 C3-A 设计，不实现 C3-B。

## 1. 批次

```text
C3-A 架构与所有权（本文件）
→ C3-B 有界队列与 admission
→ C3-C Writer 生命周期与 sync/stop/drain
→ C3-D durable 发布与 Owner ACK
→ C3-E 故障、并发、全量回归与验收
```

每批完成后暂停；未获下一批授权不得继续。

## 2. C3-B：有界队列与 admission

**目标**：建立 QueueFull 不消耗 sequence 的 admission，不启动 Worker。

**文件**

- 新增 `include/p03/journal_async_writer.hpp`（内部 queue/config 可先在 detail）
- 新增 `src/journal_async_writer.cpp` 或 `src/journal_batch_queue.cpp`
- 新增 `tests/journal_async_tests.cpp`
- CMake 接入生产/测试 target

**实现**

- `JournalQueuedBatch`：move-only `JournalBatch` + wire/memory size。
- `JournalBatchQueue`：固定容量、wire/memory 双预算、`try_push`、close/drain、snapshot。
- Owner 侧 `produce` 的预校验：identity、`validate_journal_batch`、`journal_batch_boundary`、`previous_last==produced`、batchNo 连续。
- QueueFull/Capacity/Stopped：不更新 produced/next_batch，不消耗 BatchNo，返回原 batch。
- Invalid/WrongIdentity/SequenceMismatch：Poisoned，不 admission。

**测试**

- 初始 produced=0。
- 满队列 QueueFull 后 produced/next_batch 不变；同一 batch 重试成功。
- 容量/字节预算边界。
- wire size 估算与正式 `encode_journal_batch` golden 一致。
- invalid batch / wrong identity / sequence gap 拒绝且不写队列。
- close 后拒绝 push；已接受条目可 drain。
- 无 Worker 的单线程状态测试。

**验收**：QueueFull 无 sequence gap；内存有界；不引入编码器；C2 回归通过。

## 3. C3-C：Writer 线程、sync、stop/drain

**目标**：真实 Worker 线程顺序 encode/write/sync；正常 stop 可靠。

**文件**

- `journal_async_writer.hpp/.cpp`
- `tests/journal_async_tests.cpp`
- 可能新增 `tests/journal_async_death_test.cpp`
- CMake

**实现**

- `AsyncJournalWriter` 拥有 JournalFile/JournalFileSink/JournalWriter/queue/state/worker。
- Worker 使用 `std::async(std::launch::async)` + `std::future<void>`，复用 M1C owner/finish 模式；`stop_for` 使用 future.wait_for，不 detach。
- Worker 使用 `BoundedQueue` + `WorkSignal`；FIFO 单线程 append。
- 每成功 append 发布 written；队列空或达到 `max_batches_per_sync` 时 sync；成功才发布 durable。
- stop：Owner 置 Stopping、close queue/work signal、drain、final sync、close、join；stop 幂等。
- stop_for(deadline) 只等待，不 detach；超时返回 Timeout，对象仍存活。
- Worker 异常：exception_ptr、Poisoned、close queue、丢弃未写条目并计数；stop 重抛；未观察析构 terminate。
- Poisoned：不 final sync、不写剩余条目，快速退出，避免无限 drain。

**测试**

- 正常 enqueue→write→sync→stop。
- 多批次 group commit、`max_batches_per_sync=1`。
- 队列有数据时 stop；空闲 stop；重复 stop。
- 队列满时 Worker 阻塞/释放、stop 竞态（Owner 串行）。
- stop_for 超时后 retry stop。
- Worker write/sync/encode 失败；队列剩余处理。
- unobserved worker failure death test。

**验收**：正常 drain 不丢已 admission；Poisoned 不无限等待；无残留线程；stop 幂等。

## 4. C3-D：durable 发布与 Owner ACK

**目标**：Owner 只读发布状态，不访问 Writer 内部。

**实现**

- `AsyncJournalSharedState`：mutex 保护 produced/written/durable/ack、boundaries、state/fault/queue stats。
- Writer 发布 written/durable；只发布已成功的 sync。
- `snapshot`/poll 返回最新累计状态；不建 completion queue，慢 Owner 不导致无界积压。
- Owner `acknowledge` 在 mutex 下按 C2 规则校验最新 durable，更新 acknowledged；不调用 Writer/文件。
- 建议提取无状态 ACK 校验 helper，C2 JournalWriter 与 C3 owner 共用，避免规则分叉。
- ACK 不持久化、不授权发送；Poisoned/Stopped 后仅可确认已发布 durable。

**测试**

- durable 只在 sync 成功后发布；失败不发布。
- Owner ACK latest/duplicate/stale/wrong identity/epoch/future/invalid/not durable。
- ACK 零 WriteFile/Flush；文件字节不变。
- Owner 长时间不 poll 不导致内存增长；最新 snapshot 保留。
- Poisoned 后 ACK 冻结 durable；不自动恢复 Writer。
- produced/written/durable/ack 不变量。

**验收**：ACK 不越过 durable；Owner 不访问 Writer 内部；无 completion 队列满问题。

## 5. C3-E：故障、并发与最终回归

**实现/测试**

- 真实 JournalFile + real sink + 测试 BlockingSink（控制 write/sync 阻塞）。
- QueueFull 下 worker 阻塞、释放后 drain。
- stop/enqueue 串行竞态；stop_for 超时；重复 stop。
- Worker failure/exception、close failure/unknown、queue 残留/dropped 计数。
- 有界内存压力测试（capacity/wire/memory）。
- Debug/Release/ASan 全量；C1/C2-B/C2-C/C2-D、Phase B/C0、Worker death、Ingress 回归。
- TSan 若可用则执行；不可用明确记录，不以 ASan 替代。
- SHA256 证据与 C3 报告。

**最终验收**：队列/线程有界，失败封闭，prefix 不变量保持，不产生 recovered/ACK 持久化/发送资格。

## 6. 十个问题的直接回答

1. **produced 语义迁移**：Owner admission 成功后才把 produced 推进到 Batch boundary；QueueFull 不推进。Writer 线程的 C2 produced 是内部写入进度，公共 snapshot 使用 Owner produced。
2. **QueueFull 不消耗 sequence**：BatchNo/sequence 已在 batch 中；只有 queue.try_push 成功才更新 produced/next_batch；失败返回原 batch，用同一 boundary 重试。
3. **谁拥有 JournalWriter/JournalFile**：Writer 线程独占；AsyncJournalWriter 拥有对象并保证 join 后才析构。Owner 只读发布状态。
4. **如何发布 durable completion**：Writer sync 成功后写共享状态（mutex）；Owner poll 最新累计 snapshot；无 completion queue，通知可合并/延迟但不丢失累计 durable。
5. **Owner 如何安全 ACK**：在共享 mutex 下对最新 durable 做 identity/epoch/boundary 校验，只更新 acknowledged；不调用 Writer、不 I/O。
6. **stop/drain/join 竞态**：Owner 单生产者；stop 线性化于 accepting=false + queue close；Worker drain 已接受项、final sync、close、join；stop 幂等；stop_for 超时不 detach。
7. **worker failure 阻断 admission**：Writer 置 Poisoned/close queue；produce 在状态锁下看到 Poisoned 返回；剩余 admitted 未写项被丢弃并记录，不伪装成功。
8. **队列/内存上界**：固定容量 + wire/memory 双预算 + 一个 Writer encode buffer；不使用无界备用队列；QueueFull 无 sequence。
9. **可复用 M1C 机制**：BoundedQueue、WorkSignal、owner/finish、exception_ptr、未观察 failure terminate、child death-test；不重写 Worker 框架。
10. **是否批准 C3-B**：建议在批准本设计后授权 C3-B；不自动授权 C3-C/D/E。

## 7. 风险

- CloseUnknown P2、借用生命周期由 Async 所有权收紧但仍需明确。
- 真实掉电未验证；ACK 不持久化；TSan 未执行。
- Recovery、Writer Thread 之后的 queue/gate、发送资格仍属后续阶段。
- 多 producer 不支持；如未来需要，必须新增 admission 序列化与 boundary 分配设计。

**结论：C3-B 可实施，但必须保持 QueueFull 不消耗 sequence、Writer 单线程独占文件、Owner 只通过发布状态 ACK。**
