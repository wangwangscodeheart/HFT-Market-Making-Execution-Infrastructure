# M1D Phase C C3-D Durable / ACK Contract

日期：2026-12-06（Asia/Tokyo）。本文只做 C3-D1 契约设计；不实现 C3-D2/D3/D4，不修改源码、测试、CMake、V1.1 或 ADR。

## 1. 基线事实

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- `origin/main`：同一 commit
- C3-C 第三次验收 PASS；C3-C P1 race fix 仍在当前未提交工作树中。
- `JournalWorker` 当前拥有 JournalFile/Sink/Writer/Admission/WorkSignal/future；`JournalWriter` 只由 Worker 访问。
- 当前 `JournalWorkerSnapshot` 主要是测试观察：包含 admission snapshot、writer sequences、processed、max in-flight、fault、phase；尚未定义正式跨线程 durable/ACK 发布。
- C2 `JournalWriter::acknowledge` 是顺序 Writer 的进程内 ACK；不能由 Owner 直接跨线程调用。

## 2. 状态所有权

| 状态 | 写入者 | 读取者 | 同步 |
|---|---|---|---|
| admitted_sequence / last_admitted | Owner `admit` | Owner snapshot | `JournalWorker` state mutex |
| writer_produced / last_written | Worker | Owner snapshot | state mutex |
| written / last_written | Worker | Owner snapshot | state mutex |
| durable / last_durable | Worker | Owner snapshot/ACK | state mutex |
| acknowledged / last_acknowledged | Owner `acknowledge` | Owner snapshot | state mutex |
| state / phase / fault | Worker + stop | Owner snapshot | state mutex |
| queue depth / budget | Admission/Worker | diagnostic snapshot | admission mutex；非核心前缀快照 |

`JournalWriter` 的私有 produced/written/durable/ack 字段不直接暴露；Worker 在 append/sync 成功后把不可变副本发布到共享 snapshot。Owner ACK 不触碰 Writer。

## 3. Snapshot 原子性

新增正式 Owner snapshot（建议扩展现有 `JournalWorkerSnapshot`，字段只追加）：

```text
snapshot_version
admitted_sequence
writer_produced_sequence
written_sequence
durable_sequence
acknowledged_sequence
last_admitted
last_written
last_durable
last_acknowledged
state / phase / fault
```

规则：

- 所有核心前缀字段在同一个 `state_mutex_` 内复制；不把多个 relaxed atomic 拼成复合状态。
- `snapshot_version` 在每次 admitted/written/durable/ack/fault/phase 更新时递增；仅用于观察变化，不替代 mutex。
- `last_*` 使用 `JournalBatchBoundary` 值拷贝，无悬空引用。
- QueueSnapshot/预算可另列为诊断字段，明确“不保证与核心前缀同一原子时间点”。
- 不做无界 completion queue；最新累计 snapshot 可合并，Owner 慢消费只丢失中间通知，不丢失累计事实。

Owner `admit` 必须在 state mutex 内调用 `admission_.admit` 并在成功后更新 admitted；这样 Worker 发布 written 前会先等待 admitted 更新，避免 snapshot 出现 `written > admitted`。锁顺序为 state→admission。Worker `complete` 先释放 admission 再取 state，不反向持锁。

## 4. Durable 发布契约

Worker：

1. `JournalWriter::append` 成功后，将 `produced/written/last_written` 复制到 snapshot。
2. `JournalWriter::sync_durable` 成功返回后，才复制 `durable/last_durable`。
3. sync 失败/异常：不更新 durable；发布 Fault，保留旧 durable。
4. stop/FinalSync：只发布已经成功 sync 的 durable；FinalSync no-op 不制造新 durable。
5. Worker 失败/关闭：不发布虚假 durable；`last_durable` 不回退。

不变量：

```text
acknowledged <= durable <= written <= writer_produced <= admitted
```

`last_written`/`last_durable` 必须来自正式 `JournalBatchBoundary`，包含 writer identity、batchNo、first/last/previous boundary；不能只发布裸 sequence。

## 5. Owner ACK

Owner ACK 由 Owner 线程调用 `JournalWorker::acknowledge(JournalDurabilityAcknowledgement)`；实现必须在 state mutex 内：

1. 校验 `ack.writer` 与 Worker identity/epoch。
2. 无 `last_durable` → NotDurable。
3. batch/seq 超过 latest durable → FutureBoundary。
4. batch 等于 latest durable 但 seq 不匹配 → InvalidBoundary。
5. 旧 ACK → Stale，不改变 acknowledged。
6. 精确 latest durable → Accepted；若已相同 → Duplicate。
7. 只更新 acknowledged/last_acknowledged，不改变 durable/written/writer-produced/admitted。
8. 不调用 JournalWriter、不做 WriteFile/Flush、不持久化 ACK、不授予发送资格。

复用 C2 `JournalAckStatus` 语义。建议把 C2 的 ACK 规则提取为无状态 helper（`JournalAckTracker`/`apply_durable_ack`），C2 顺序 Writer 与 C3 Owner ACK 共用，避免两套规则分叉。

Poisoned/Stopped 后：仍可 ACK 已发布的 latest durable boundary；不能 ACK 未 durable/future。ACK 不恢复 Worker，不增加 durable。

## 6. Fault / Stop 交错

- Worker `fail_closed`：先关闭 Admission，再发布 Fault；durable/last_durable 保持；不自动 ACK。
- Owner 未读取 snapshot：最新累计 snapshot 保留；无 completion queue、无无界积压。
- sync 成功但 Owner 未读：snapshot 已更新 durable；下次读取直接看到新值。
- 写入/sync 失败：Fault + 旧 durable；不得发布新 durable。
- Stop 与 ACK：state mutex 串行；ACK 只读 latest durable，不触碰文件；stop 不改写 durable/ack。
- Stop 与 Snapshot：snapshot 只复制状态，不阻塞 Worker 的 file I/O 等待；stop 文件 close 在 join 后。
- Worker 已 Faulted：snapshot 可解释；ACK 仅旧 durable；不伪报正常 Drain。
- **线性化点（2026-12-07 补充）**：`Faulted` 表示故障已发布且 Admission 已按 close-first 关闭，不表示 in-flight 已结算或 Worker 已 Joined。当前 in-flight token 由随后 `complete_item()` 释放，二者不是同一线性化点；`Faulted + AdmissionClosed + in-flight=1` 是合法过渡态。只有 stop/join 后的最终快照要求 `in_flight=0`；queued residue 按 C3-E 契约保留并可审计。

## 7. 锁顺序

固定：

```text
JournalWorker state_mutex_
  -> Admission mutex (owner admit / diagnostic snapshot)
  -> BoundedQueue mutex
```

Worker `complete` 先释放 Admission/BoundedQueue，再取 state；不存在 admission→state 的持锁嵌套。`JournalFile`/Writer 只由 Worker 访问。`stop` 的 state 临界区与 admission close 分离；不持 state 等 join。ACK 只持 state，不做 I/O。

## 8. 测试矩阵

1. 入队未写入：admitted>0，written=0。
2. 写入未 sync：written>0，durable=0。
3. sync 成功后 durable/written/last_durable 正确。
4. Owner 读旧 snapshot 后再读新 snapshot；version 单调。
5. group commit：多 Batch 一次 sync，durable 到 C。
6. duplicate ACK：Duplicate，ack 不变。
7. stale ACK：Stale，ack 不回退。
8. wrong identity/epoch：拒绝。
9. future/invalid/not durable ACK：明确错误。
10. sync failure：Fault，durable 不推进。
11. Worker fault 与 snapshot 并发：无虚假 durable。
12. Stop 与 ACK 并发：latch 受控，无死锁，ACK 仅 durable。
13. ACK 零 I/O：CountingIo 真实 Win32 计数不增加。
14. 多 Batch 连续性、last boundary 精确。
15. Debug/Release/ASan 全量。
16. TSan 可用则执行；不可用明确记录，不以 ASan 替代。

## 9. 建议实施批次

- **C3-D2**：正式 snapshot、admitted 更新、writer-produced/written/durable/last boundary、version；无 ACK。
- **C3-D3**：Owner ACK 方法/共享 ACK helper、identity/epoch/boundary/duplicate/stale/future、零 I/O 测试。
- **C3-D4**：Fault/Stop 并发、snapshot/ACK 交错、全量回归、证据与 C3-D 验收准备。

## 10. 条件与结论

当前 C3-C 的 P1 race fix 仍在未提交工作树；C3-D2 应继续使用该工作树并在下一次授权前不 commit/push。

设计满足：

- 单 Writer 所有权；
- 复合 snapshot 一致性；
- durable 仅由成功 sync 发布；
- Owner ACK 仅确认 durable、不碰 Writer/文件；
- Fault/Stop 不回退 durable、不伪造新 durable；
- 无 completion queue、无发送资格。

**结论：具备进入 C3-D2 的条件，需独立授权。**