# M1D Phase C C2-B Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做独立只读审查、必要测试重跑和本报告；未修改生产源码、测试、CMake、历史证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无 tracked diff。
- B1/B2/B3 源码、报告、原始证据保留。

## 2. Durable Prefix 状态机复核

**结论：成立。**

`journal_writer.cpp:85-108` 的 `sync_durable`：

1. Poisoned → 返回 Poisoned，不调用 sink。
2. 无 `JournalSyncSink` → Unsupported，不伪造 durable。
3. `sync_sink_->ready()==false` → NotReady、Poisoned、durable 不变，不调用 sink。
4. `durable == written` → no-op、`synced=false`、不调用 Flush。
5. 有新增 written → 捕获 `last_written`，调用一次 sink sync。
6. sync 失败 → SyncFailed、Poisoned、durable 不变。
7. sync 抛标准异常 → SinkException、Poisoned、durable 不变。
8. sync 抛 `bad_alloc` → AllocationFailure、Poisoned、durable 不变。
9. sync 明确成功 → durable 推进到捕获的完整 written boundary，并记录 `last_durable`。

不变量：

```text
0 <= durable <= written <= produced
```

源码审查确认：

- append 成功只推进 produced/written，不推进 durable。
- written 只在完整 Header+Records+Trailer 被接受后推进。
- durable 没有从文件长度、可读性、CRC 或内存猜测推进的路径。
- partial Batch/Trailer 失败不会推进 written/durable。
- Poisoned 后 append/sync 拒绝；既有 durable 不回退。
- Exhausted 后 append 返回 CounterExhausted，不 wrap；已 written 前缀仍可 sync。
- Snapshot 与内部 durable/last_durable 一致。

## 3. Group Commit

**结论：正确。**

- 多个完整 Batch 可一次 sync；durable 直接推进到最后一个连续 written boundary。
- 不越过缺口；不使用磁盘扫描推断。
- 重复 sync 或 `durable==written` 时不重复 Flush。
- 有新增 written 时只 sync 一次。
- `JOURNAL_WRITER_group_commit_advances_to_last_written` 验证 3 Batch、1 次 sync、durable batch 3。

## 4. UnsupportedSync

**结论：符合 C2-A。**

- 普通 Phase B `JournalSink` 无 sync：`sync_durable` 返回 `Unsupported`。
- state 保持 Healthy；produced/written 不变；durable 保持 0。
- 不 poison、不调用 Flush、不伪成功。
- Unsupported 后仍允许 append，Phase B 语义不变。

## 5. Sink 能力与生命周期

- `JournalSyncSink` 只增加 `sync()` 与 `ready()`；无复杂继承。
- `journal_file_sink.hpp:12` 的 `ready()` 直接返回真实 `JournalFile::ready()`。
- `JournalFileSink` 只借用 `JournalFile`，不拥有/关闭 HANDLE；未发现双重所有权或重复关闭。
- 构造要求 `JournalFile` Ready；文件关闭、CloseFailed、CloseUnknown 后 write/sync 均拒绝。
- `JOURNAL_FILE_SINK_sync_after_close_fails`、`write_after_close_fails`、CloseFailed/CloseUnknown 测试通过。
- `ready()` 只表示当前同步通道可用，不是对象生命周期管理；JournalFile 必须比 Sink/Writer 活得久。这是调用方前置契约，测试不能证明悬空引用绝对不可能。
- `JournalWriter` 构造强制 `writer.journal == header.journal` 且 `writer.writer_epoch == header.created_writer_epoch`（`journal_writer.cpp:11-16`）。

## 6. B3 no-op after close 修复复核

**结论：彻底修复。**

- 红灯测试 `JOURNAL_WRITER_sync_noop_after_file_close_is_rejected` 在旧代码上失败：durable==written 后关闭文件，再次 sync_durable 返回 None；证明的是真实 JournalFile 已关闭，不是仅模拟 unavailable。
- 修复：`journal_writer.hpp:20` 增加 `JournalSyncSink::ready()`；`journal_writer.cpp:90-91` 在 no-op 前检查；未 Ready 返回 NotReady 并 Poisoned。
- 绿灯：12 assertions 通过；durable 保持 1；不调用额外 Flush；不 reopen/repair；不重复关闭。
- `JOURNAL_WRITER_sync_noop_with_unready_sink_does_not_call_sync` 进一步验证 sink sync 调用次数保持 1，未发生额外同步。

## 7. 异常安全

独立复核：

- 编码失败、allocation failure、sink 短写/零进展/失败/抛异常：written/durable 不推进，Poisoned。
- partial Record/Trailer：written/durable 不推进。
- complete written + sync 失败：written 保留、durable 冻结、Poisoned。
- 已有 durable 后再次失败：durable 保持，后续 append/sync 拒绝。
- Poisoned 后 sync 返回 Poisoned，不再调用 sink。
- Exhausted 保持前缀不变量。
- 错误分类：SyncFailed / SinkException / AllocationFailure / NotReady / Unsupported / Poisoned。
- 合理 fail-stop；没有自动重试、reopen、truncate 或修复。

## 8. 真实文件证据

- `JOURNAL_WRITER_real_file_sink_sync_advances_durable`：真实 CREATE_NEW + Header，两个完整 Batch，两次 FlushFileBuffers 成功，关闭后正式解码 identity/epoch/sequence/CRC。
- `JOURNAL_WRITER_real_file_batches_readable_before_sync_but_not_durable`：两个完整 Batch 写入后未 sync，durable 仍为 0；关闭后可读回并正式解码，但明确不据此推断 durable。
- `JOURNAL_WRITER_sync_after_file_close_poisons`：关闭后 sync 返回 NotReady，Poisoned，durable 不变。
- 真实 `FlushFileBuffers` 失败无法稳定确定性注入，使用 seam 测试；未把 seam 成功冒充真实磁盘故障证据。
- 未出现自动删除、覆盖、截断或 reopen。

## 9. 独立测试结果

| 验证 | 结果 |
|---|---|
| B3/C2-B 专项 | **39/39** |
| Debug 全量 CTest | **460/460** |
| Debug aggregate | 459 cases / 0 failed / 94,772 assertions |
| Release 全量 CTest | **460/460** |
| Release aggregate | 459 cases / 0 failed / 94,772 assertions |
| MSVC ASan 全量 CTest | **460/460**；exit 0；38.24s；stderr 0 字节；无 ASan marker |
| C1 file-related 回归 | **40/40** |
| Phase B/C0 + Writer 回归 | **50/50** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行；C2-B 无线程。

B3 SHA256 清单 37/37 校验通过；测试后无残留 child process。

## 10. 缺陷与风险

### P0

无。

### P1

无。B3 发现并修复了一个 P1 级契约缺口（关闭后 no-op 伪成功），当前已关闭。

### P2

1. `CloseUnknown` 沿用 C1：seam 在底层 close 前抛异常时可能放弃未关闭 HANDLE；不宣称绝对无泄漏。
2. 真实掉电/真实 FlushFileBuffers 故障未验证；seam 不能替代真实 OS/硬件故障证据。
3. `JournalFileSink`/`JournalWriter` 借用生命周期由调用方保证；`ready()` 不能防止已销毁 JournalFile 的悬空引用。

### P3

1. `NotReady` 的 `JournalDurableResult.error` 精确，但 `JournalWriterFault.error` 仍使用旧 `JournalAppendError::SyncFailed`，没有单独的 NotReady fault 值。
2. 未直接测试 Writer append-after-file-close；底层 Sink write-after-close 已测试，Writer 会沿 fail-closed 路径 Poisoned。
3. 未实现 Owner ACK、Writer 线程、队列、Recovery、Dispatch Gate、发送资格。
4. TSan 未执行。

## 11. 最终回答

1. B1/B2/B3 是否满足 C2-A 设计：**是**；B3 的 ready/no-op 修复是安全收紧，不改变持久化语义。
2. Durable Prefix 是否只由成功 sync 推进：**是**。
3. Group Commit 是否正确：**是**；只推进完整连续 written，不越过 partial。
4. Poisoned 后是否保持可信前缀：**是**；durable 冻结，append/sync 拒绝。
5. no-op after close 是否彻底修复：**是**；NotReady + Poisoned，不 Flush、不 reopen。
6. Sink 生命周期是否存在当前阻断问题：**无**；借用契约明确，关闭/失败/未知后拒绝使用。
7. 是否存在 P0/P1：**无**。
8. 是否满足 C2-B 验收条件：**是**。
9. 是否建议申请 C2-C 授权：**建议申请**；本轮不自动进入 C2-C。

**PASS**
