# M1D Phase C C2-B / B3 Report: Fault Verification and Full Regression

日期：2026-12-05（Asia/Tokyo）。本轮只完成 B3，不实现 Owner ACK、Writer 线程、队列、Recovery 或发送资格；未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- 保留 B1/B2 及 C1 全部未提交成果；V1.1/ADR、Core/OMS/Risk/Funds/LocalDispatchGate 未修改。

## 2. B3 发现的契约缺口与最小修复

### 2.1 断线前实际落盘状态

B3 新增测试：

```text
JOURNAL_WRITER_sync_noop_after_file_close_is_rejected
```

旧实现：

1. Batch 完整写入；
2. sync 成功，`durable == written`；
3. 显式关闭 `JournalFile`；
4. 再次 `sync_durable()`；
5. 因为 `durable == written` 直接 no-op 返回 `None`，未检查底层 sync 通道已关闭。

这是契约缺口：C2-A 的 no-op 条件只写了“无新增 written”，没有写“底层 JournalFile 仍 Ready”。B3 将其最小收紧为：**no-op 之前必须确认 sync sink 就绪**。

最小修复：

- `JournalSyncSink` 增加 `[[nodiscard]] virtual bool ready() const noexcept`。
- `JournalFileSink::ready()` 返回真实 `JournalFile::ready()`。
- `JournalSyncError` 增加 `NotReady`。
- `JournalWriter::sync_durable()` 在 `durable == written` no-op 之前检查 `sync_sink_->ready()`；不 Ready 时返回 `NotReady`，Writer Poisoned，durable 保持不变。
- 未 Ready 时不调用 sink sync，因此不产生额外 Flush。
- 普通 Phase B `JournalSink` 无 sync，仍返回 `Unsupported`，不伪造 durable。

红灯证据：`JOURNAL_WRITER_sync_noop_after_file_close_is_rejected` 在旧代码上失败，`result.error == None` 而非拒绝。修复后 12 assertions 通过。

## 3. Durable 不变量

```text
0 <= durable <= written <= produced
```

独立检查结果：

- append 成功只推进 produced/written，不推进 durable。
- durable 只在 `sync_durable` 成功返回后推进到同步前捕获的 `written_sequence`/`last_written`。
- sync 失败、抛标准异常、抛 `bad_alloc`：durable 不变，Writer Poisoned。
- durable == written 且 sink ready：no-op，`synced=false`，不调用 Flush。
- group commit：多 Batch 一次 sync，durable 推进到最后一个完整 written boundary。
- partial Batch/Trailer：written、durable 都不推进。
- Poisoned 后 append/sync 拒绝；已有 durable 冻结。
- Exhausted 后 append 返回 CounterExhausted，但已 written 前缀仍可 sync。
- Snapshot 的 durable/ last_durable 与内部状态一致。

## 4. UnsupportedSync

- 仅当 Writer 由普通 `JournalSink` 构造时出现。
- 返回 `JournalSyncError::Unsupported`。
- state 保持 Healthy；produced/written 不变；durable 保持 0。
- 不 poison、不调用 Flush、不伪造 durable。
- Unsupported 后允许继续 append，符合 Phase B 兼容性。

## 5. JournalFileSink 生命周期

- `JournalFile` Ready 时：write/sync 成功；真实文件写回可解码。
- 文件正常关闭后：write 失败，sync 失败。
- `CloseFailed` / `CloseUnknown` 后：write/sync 拒绝；`ready()` 为 false。
- 未 Ready 的文件不能构造 `JournalFileSink`。
- Sink 只借用 JournalFile，不拥有/关闭 HANDLE；未观察到重复关闭。
- Writer/File 生命周期仍由调用方保证：JournalFile 必须比 Sink/Writer 活得久。测试不能证明悬空引用绝对不可能，只验证契约内的关闭行为。

## 6. 故障注入结果

| 场景 | 结果 |
|---|---|
| sync 返回失败 | SyncFailed / Poisoned / durable 不变 / sink sync 1 次 |
| sync 抛标准异常 | SinkException / Poisoned / durable 不变 |
| sync 抛 bad_alloc | AllocationFailure / Poisoned / durable 不变 |
| sink 短写/零进展 | 沿用 Phase B，written/durable 不推进，Poisoned |
| Record 部分写入 | written/durable 不推进，Poisoned |
| Trailer 部分写入（差 1B） | written/durable 不推进，Poisoned |
| complete written + sync 失败 | written 保留，durable 冻结，Poisoned |
| 已有 durable 后再次失败 | 既有 durable 保持，后续 append/sync 拒绝 |
| Poisoned 后 sync | Poisoned，不再调用 sink |
| Exhausted | append 拒绝，最后一次 written 可 sync |
| 错 identity/epoch | 构造或 append 阶段拒绝，不写 sink |
| Header limits | 构造拒绝 |

## 7. 真实文件证据

- `JOURNAL_WRITER_real_file_sink_sync_advances_durable`：
  - 真实 `CREATE_NEW` + 192B Header；
  - 两个完整 Batch；
  - 两次 `FlushFileBuffers` 成功；
  - 关闭后读回，正式 `decode_journal_batch` 验证两 Batch，boundary last=2。
- `JOURNAL_WRITER_real_file_batches_readable_before_sync_but_not_durable`：
  - 真实写入两个完整 Batch；
  - 未 sync，durable 仍为 0；
  - 关闭后可读回并正式解码两 Batch；
  - 读回成功不被解释为 durable。
- `JOURNAL_WRITER_sync_after_file_close_poisons`：
  - 文件关闭后 sync 返回 `NotReady`，Writer Poisoned，durable 不推进。
- 真实 `FlushFileBuffers` 失败无法稳定确定性注入；使用 seam 测试，未声称真实磁盘故障证据。
- 未自动删除、覆盖、截断、reopen 或修复文件。

## 8. 测试结果

| 验证 | 结果 |
|---|---|
| B3 C2-B 专项 | **39/39** |
| Debug 全量 CTest | **460/460** |
| Debug aggregate | 459 cases / 0 failed / 94,772 assertions |
| Release 全量 CTest | **460/460** |
| Release aggregate | 459 cases / 0 failed / 94,772 assertions |
| MSVC ASan 全量 CTest | **460/460**；exit 0；34.57s；stderr 0 字节；无 ASan marker |
| C1/B1 file-related 回归 | **40/40** |
| Phase B/C0 + Writer 回归 | **50/50** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行；C2-B 无线程。

测试后检查无残留 child process。

## 9. 剩余风险

- `CloseUnknown` P2 沿用 C1：seam 在底层 close 前抛异常时可能放弃未关闭 HANDLE；不宣称绝对无泄漏。
- 真实掉电安全未证明；成功 Flush 仅表示 OS 报告成功。
- `JournalFileSink`/`JournalWriter` 借用生命周期由调用方保证；不能消除所有悬空引用可能。
- 未实现 Owner ACK、ACK 持久化、Recovery、Dispatch Gate、发送资格。
- C2-B 不实现 Writer 线程/bounded queue；C3 未授权。
- 真实 `FlushFileBuffers` 故障由 seam 模拟，不是真实 OS 故障证据。
- TSan 未执行。

## 10. Git 与 B3 结论

- HEAD 不变；B3 源码/测试未提交。
- `git diff --check` 干净；受保护架构文件无 diff。
- B3 未发现新的 P0/P1；发现并修复了一个 P1 级契约缺口（关闭后 no-op 伪成功）。
- 证据：`project03/evidence-local/2026-12-05-m1d-c2b-b3/`

**B3 结论：PASS（具备 C2-B 最终独立验收申请条件）**。不等于 C2-B 已正式独立验收，也不自动授权 C2-C。
