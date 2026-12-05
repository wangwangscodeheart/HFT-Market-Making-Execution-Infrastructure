# M1D Phase C C3 Architecture: Async Journal Writer

日期：2026-12-05。本文只做 C3-A 设计；不修改源码、测试或 CMake，不实现 C3-B。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`，`main`，HEAD `c6b687a...`。
- C1/C2-B/C2-C/C2-D 已最终验收；Phase B Writer、C1 JournalFile、C2 Sink/durable/ACK 保留。
- 可复用 M1C：`BoundedQueue`（固定槽 FIFO/close drain）、`WorkSignal`（合并唤醒）、owner/finish + `exception_ptr`、未观察 worker failure 析构 fail-stop、death-test 方法。
- 不修改 V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds。

## 2. 线程与所有权

- **Owner 线程**：唯一调用 `produce`、`acknowledge`、`stop`，读取 `snapshot`；不直接访问 JournalWriter/JournalFile。
- **Writer 线程**：唯一访问 `JournalWriter`、`JournalFileSink`、`JournalFile`；负责 encode/write/sync、written/durable 发布、final sync/close。
- **队列**：`BoundedQueue<QueuedBatch>`；payload move-only；admission 成功后 Owner 不得再修改。
- **共享状态**：`AsyncJournalSharedState` 由 mutex 保护；Writer 发布 written/durable/state/fault；Owner 写 acknowledged。Owner 不读 Writer 内部字段。
- `AsyncJournalWriter` 拥有 file/sink/writer/queue/worker，析构必须在 worker join 后销毁它们；对象不可在运行中移动。
- Worker 采用 `std::async(std::launch::async)` + `std::future<void>`，复用 M1C 的 owner/finish 模式；`stop_for` 用 `future.wait_for`，不 detach。

## 3. API 与状态

```text
AsyncJournalState: Starting, Healthy, Poisoned, Exhausted, Stopping, Stopped
AsyncJournalProduceError: None, QueueFull, CapacityExceeded, Stopped,
  Poisoned, Exhausted, InvalidBatch, WrongWriter, SequenceMismatch, InternalFailure
AsyncJournalStopError: None, Timeout, WorkerFailed, FinalSyncFailed,
  CloseFailed, CloseUnknown, InternalFailure

produce(JournalBatch) -> result + optional rejected batch
snapshot() -> produced/written/durable/ack + boundaries + queue/fault
acknowledge(JournalDurabilityAcknowledgement) -> JournalAckResult
stop() / stop_for(deadline) -> AsyncJournalStopResult
```

`produced` 为 Owner admission 后的连续 boundary；`written/durable` 由 Writer 发布；`acknowledged` 由 Owner 显式 ACK。恒等式：

```text
acknowledged <= durable <= written <= produced
```

## 4. Produced 与 admission

- BatchNo 与 sequence 由 Core/Owner 在 produce 前组成；C3 不重新分配。
- admission 线性化：Owner 持共享状态 mutex，校验 batch 连续性、wire/memory 预算，`queue.try_push` 成功后更新 `produced`/`next_batch`；失败不改 produced/next_batch。
- **QueueFull/CapacityExceeded/Stopped 不消耗 sequence/BatchNo**；拒绝结果返回原 batch，调用方用同一 batch 重试。
- 队列满后不得生成新 BatchNo；下一次 admission 必须仍使用原 batch boundary。
- encode 在 Writer 线程执行；队列只持有 immutable `JournalBatch`，减少 Owner CPU 和重复编码。
- Owner 只用 `validate_journal_batch` + `journal_batch_boundary` 校验格式/identity/连续 boundary；Writer append 再校验一次。没有第二套编码器。
- 非法 batch/identity/sequence 是协议故障：Poisoned，不 admission，不伪造 produced。

## 5. 队列与内存上界

- `queue_capacity` 1..65536；`max_queued_wire_bytes` 与 `max_queued_memory_bytes` 显式配置。
- 每个条目是一 Batch，不拆分/合并；条目保存 wire size 与 vector capacity 估算的内存大小。
- `try_push` 不阻塞、不分配；QueueFull 直接返回。
- `max_batches_per_sync` 限制 group commit 规模；Writer 一次编码最多一个 Batch。
- 总内存上界约为 queued memory + 一个 Writer encode buffer；不使用无界备用队列。
- 队列 close 后拒绝新 admission，但允许 Writer drain 已接受条目。

## 6. Writer 线程与 durable 发布

- Writer 用 `WorkSignal` 唤醒，`try_pop` 取 Batch；FIFO/单线程顺序 append。
- 每成功 append 一个完整 Batch，发布 written；处理到队列空或 `max_batches_per_sync` 后调用一次 `sync_durable`。
- 只有 sync 明确成功后才发布 durable 到 `written` boundary；sync 失败/异常 → Poisoned，durable 冻结，不继续写。
- durable 发布使用共享状态 mutex；Owner 读取到的是已提交的 cumulative snapshot。
- **不使用 completion queue**：最新 durable 快照可合并，Owner 慢消费或丢失中间通知不会造成无界积压；中间 boundary 无需逐条确认。
- Worker 不发布任何未 sync 的 durable；文件可读/CRC 正确不构成 durable。

## 7. Owner ACK

- Owner 在共享状态 mutex 下读取最新 `last_durable`，校验 identity/epoch/batch/sequence，再更新 acknowledged；不访问 Writer。
- 复用 C2 ACK 规则（最新 durable、Duplicate/Stale/WrongIdentity/WrongEpoch/Invalid/Future/NotDurable）。
- ACK 不调用 Writer、不做 WriteFile/Flush、不持久化、不授予发送资格；Poisoned/Stopped 后仍可确认已发布的 durable boundary。
- C2 `JournalWriter::acknowledge` 保持顺序 API；C3 建议提取无状态 ACK 校验 helper，避免复制规则。

## 8. Stop / Drain / Join

- `stop` 由 Owner 调用：共享状态置 Stopping、拒绝新 admission、close 队列、close WorkSignal，等待 Worker drain → final sync → close file → join。
- stop 线性化点为 `accepting=false` + queue close；Owner 单生产者，produce/stop 不并发。
- 正常 drain 不丢已 admission 条目；Poisoned 时 Worker 丢弃剩余 payload，记录 `dropped_batches`/fault，不无限等待。
- stop 幂等；`stop_for` 超时返回 Timeout，不 detach、不销毁运行中的 Worker；析构仍必须阻塞 join（unobserved failure fail-stop）。
- 正常 final sync 失败 → Poisoned/FinalSyncFailed；close 失败/未知 → CloseFailed/CloseUnknown，不 reopen/repair。

## 9. 故障与 fail-stop

- Worker 捕获异常 → exception_ptr、Poisoned、close 队列、丢弃未写条目、发布 fault；stop 重抛，未观察析构 terminate（M1C 原则）。
- write/encode/bad_alloc 失败：written/durable 不推进，Poisoned；partial 尾部不重试、不自动修复。
- queue full 不 poison；只拒绝 admission，保留原 batch。
- Owner 非法 protocol 输入 poison；QueueFull/Stopped 仅拒绝。
- 任何 failure 都不产生虚假 durable、ACK、recovered prefix 或发送资格。

## 10. 并发与测试边界

- 单 Producer、单 Writer、FIFO；不实现多 producer。
- 共享状态 mutex 保护跨线程发布；不加锁-free 复杂度。
- 测试 seam：真实 `JournalFile` + `JournalFileSink` + 测试 `BlockingSink` 控制 write/sync 阻塞；不引入生产 StepHarness。
- 单线程可验证 admission/queue/stop 状态；真实并发测试验证 thread/stop/drain/failure。
- ASan/Release/Debug 不能替代 TSan；TSan 不可用时明确记录。

## 11. ADR 与风险

- V1.1/ADR006 已规定连续前缀、cumulative ACK、Poisoned、flush 语义；C3 不需要改 ADR。
- 遗留：CloseUnknown P2、Sink/File 借用生命周期、真实掉电未验证、ACK 不持久化、TSan 未执行、Recovery/Thread/Queue 之前未实现。

**结论：C3 应将 C2 的顺序持久化契约封闭在 Writer 线程内，通过有界 admission 和发布快照扩展到异步，不改变 durable/ACK 的事实来源。**
