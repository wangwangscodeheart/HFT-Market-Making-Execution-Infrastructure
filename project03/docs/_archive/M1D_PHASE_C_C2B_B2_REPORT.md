# M1D Phase C C2-B / B2 Report: Durable Prefix

日期：2026-12-05（Asia/Tokyo）。本轮只实施 B2，不实现 Owner ACK、Writer 线程、队列、Recovery 或发送资格；未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- 保留 B1 及 C1 全部未提交成果；V1.1/ADR、Core/OMS/Risk/Funds/LocalDispatchGate 未修改。

## 2. 修改文件

- `project03/include/p03/journal_writer.hpp`
- `project03/src/journal_writer.cpp`
- `project03/tests/journal_writer_tests.cpp`
- `project03/tests/journal_commit_tests.cpp`
- B1 已接入的 `journal_file_sink.hpp/.cpp` 和 CMake 保持不变。

## 3. sync_durable API

```text
JournalDurableResult JournalWriter::sync_durable();
```

返回：

- `JournalSyncError`：None / Unsupported / Poisoned / SyncFailed / SinkException / AllocationFailure / InternalFailure；
- Writer state；
- 是否实际执行并成功同步（`synced`）；
- produced / written / durable sequence。

Snapshot 新增：

```text
durable_sequence
last_durable
```

`acknowledged` 未新增；B2 不消费 `JournalDurabilityAcknowledgement`。

## 4. durable 状态机

```text
0 <= durable <= written <= produced
```

- append 成功只推进 written，不推进 durable。
- `sync_durable` 在 `durable == written` 时 no-op，返回 None、`synced=false`，不调用 sink sync。
- 有新的完整 written prefix 时，对 sink 调用一次 sync；成功后才把 durable 推进到同步前捕获的 `written_sequence` 和 `last_written`。
- 失败/异常不推进 durable。
- Poisoned 后 append 和 sync 都拒绝；既有 durable 冻结。
- Exhausted 后 append 拒绝，但已 written 批次仍可 sync。
- 普通 Phase B `JournalSink` 无 sync → Unsupported，不伪造 durable，不 poison，append/written 语义不变。

## 5. Group commit

- 多个连续 Batch 完整写入后，一次 sync 可将 durable 推进到最后一个 written boundary。
- 测试覆盖 3 个 Batch 一次 sync；sink sync 调用次数为 1。
- 重复 sync 幂等，不再调用 sink。
- 不允许越过 partial Batch：written 只在完整 Header+Records+Trailer 后推进。

## 6. 失败状态

- 写入 encode/allocation/短写/零进展/失败/异常：沿用 Phase B；written 不推进，Poisoned；durable 不变。
- 部分 Batch/Trailer 写入失败：written 和 durable 都不推进；Poisoned。
- sync 返回失败：Poisoned、durable 不变、written 保留、fault=`SyncFailed`。
- sync 抛标准异常：Poisoned、durable 不变、fault=`SinkException`。
- sync 抛 `bad_alloc`：Poisoned、durable 不变、fault=`AllocationFailure`。
- Poisoned 后 sync 直接返回 Poisoned，不再调用 sink。
- `CloseFailed`/`CloseUnknown` 由 C1 的 `JournalFile` 负责；`JournalFileSink` 借用文件，不拥有/关闭 HANDLE。

## 7. 新增测试

B2 覆盖：

- durable 初始为 0；append 不推进 durable；
- 单 Batch sync 推进 durable；
- 多 Batch group commit；
- 空 sync、重复 sync no-op；
- 普通 sink Unsupported；
- sync 失败/抛异常/bad_alloc；
- Poisoned 后 append/sync 拒绝；
- partial Batch、partial Trailer 不推进 written/durable；
- 既有 durable 冻结；
- Exhausted 后已 written 前缀可 sync；
- 真实 `JournalFileSink` 两 Batch 写入、两次 sync、关闭后读回并正式解码；
- `JournalFileSink` sync after close 失败；
- B1 sink 测试、WriterEpoch 绑定、Phase B/C0/C1 回归。

## 8. 结果

- B2 专项：**32/32**。
- Debug 全量 CTest：**453/453**。
- B2 证据：`project03/evidence-local/2026-12-05-m1d-c2b-b2-debug-03/`。
- Release/ASan 未在 B2 执行；B3 负责全量回归。
- 未发现新的 P0/P1。

## 9. 剩余风险

- `CloseUnknown` P2 沿用 C1；不宣称所有异常路径绝对无泄漏。
- 真实掉电安全未证明；`FlushFileBuffers` 成功仅表示 OS 报告成功。
- TSan 未执行；C2-B 无线程。
- 未实现 Owner ACK、ACK 持久化、Recovery、Dispatch Gate、发送资格。
- C3 Writer 线程/bounded queue 未实现。
- 真实 Release/ASan 全量验收留待 B3。

## 10. Git 状态与 B3 条件

- 当前 HEAD 不变；B2 源码/测试未提交。
- `git diff --check` 干净；受保护架构文件无 diff。
- B2 具备进入 B3 的条件：B3 需补 Release/ASan 全量、真实文件故障与最终 C2-B 验收证据。

**B2 局部结论：PASS（B2 范围）**，不等于 C2 整体最终 PASS。
