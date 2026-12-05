# M1D Phase C C2 Architecture: Durable Commit / ACK

日期：2026-12-05（Asia/Tokyo）。本文只做 C2 架构设计，不修改源码、测试或 CMake，不实现 C2-B，不进入 C3/C4。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`
- C1 整体最终独立验收：PASS；Debug/Release/ASan 434/434。
- Phase B `JournalWriter` 已有 produced/written、短写/零进展/失败封闭；`JournalSink` 只有 `write`。
- C1 `JournalFile` 已有 `create_new`、`write_all`、`sync`、`close`；Header 已在创建时同步。
- `JournalDurabilityAcknowledgement` 已定义：journal identity、writer epoch、batch、durable sequence。

## 2. 设计原则

1. 不引入第二套 Batch 编码器；继续使用 `encode_journal_batch`。
2. 不修改 C1 的 FileHeader/独占/close 语义。
3. C2 仍是顺序 Writer；不实现 Writer 线程、bounded queue、Recovery、Dispatch Gate。
4. 所有磁盘事实由明确的 `write`/`sync` 返回值支持。
5. ACK 是 Owner 的进程内接受状态，不是独立持久化记录，不是 recovered 前缀，不授予发送资格。
6. 失败封闭：不猜测磁盘状态、不自动重写不完整 Batch、不自动 reopen/repair。

## 3. 最小接口

### 3.1 Sync sink

```cpp
struct JournalSyncResult {
    bool synced{};
    std::int32_t io_error{};
};

class JournalSyncSink : public JournalSink {
public:
    virtual JournalSyncResult sync()=0;
};
```

`JournalSyncSink` 是 `JournalSink` 的最小扩展；Phase B 只实现 `JournalSink` 的 sink 继续兼容。

### 3.2 JournalFile adapter

```cpp
class JournalFileSink final : public JournalSyncSink {
public:
    explicit JournalFileSink(JournalFile& file); // file.ready() required
    JournalWriteResult write(std::span<const std::byte>) override;
    JournalSyncResult sync() override;
};
```

- `write` 调用 `JournalFile::write_all`；失败映射为 `failed=true`，不重试。
- `sync` 调用 `JournalFile::sync`；失败映射为 `synced=false`，不重试。
- `JournalFileSink` 不拥有文件；`JournalFile` 生命周期由调用方保证。
- 构造要求 `file.ready()`；否则 fail-closed（抛出 `std::invalid_argument` 或由创建工厂返回错误，二选一，实施时固定）。

### 3.3 JournalWriter 扩展

```cpp
enum class JournalSyncError : std::uint8_t {
    None, Unsupported, Poisoned, SyncFailed, SinkException, InternalFailure
};
enum class JournalAckError : std::uint8_t {
    None, InvalidAck, WrongWriter, NotDurable, FutureBoundary, BoundaryMismatch
};

struct JournalDurableResult {
    JournalSyncError error{JournalSyncError::None};
    JournalWriterState state{JournalWriterState::Healthy};
    bool synced{};
    std::uint64_t produced_sequence{};
    std::uint64_t written_sequence{};
    std::uint64_t durable_sequence{};
    std::uint64_t acknowledged_sequence{};
};

struct JournalAckResult {
    JournalAckError error{JournalAckError::None};
    JournalWriterState state{JournalWriterState::Healthy};
    bool accepted{};
    std::uint64_t acknowledged_sequence{};
};

class JournalWriter {
public:
    JournalWriter(JournalSink&, JournalWriterConfig);        // Phase B, no sync
    JournalWriter(JournalSyncSink&, JournalWriterConfig);    // C2, sync-capable
    JournalAppendResult append(JournalBatch);
    JournalDurableResult sync_durable();
    JournalAckResult acknowledge(const JournalDurabilityAcknowledgement&);
    JournalWriterSnapshot snapshot() const;
};

struct JournalWriterSnapshot {
    JournalWriterState state;
    std::uint64_t produced_sequence, written_sequence;
    std::uint64_t durable_sequence, acknowledged_sequence;
    JournalBatchNumber next_batch;
    std::optional<JournalBatchBoundary> last_written;
    std::optional<JournalBatchBoundary> last_durable;
    std::optional<JournalBatchBoundary> last_acknowledged;
    std::optional<JournalWriterFault> fault;
};
```

Phase B snapshot 字段保持兼容；新增字段只能追加，不改变既有字段语义。

## 4. 前缀状态机

```text
produced -> written -> durable -> acknowledged
```

不变量：

```text
acknowledged <= durable <= written <= produced
```

| 前缀 | 推进条件 | 推进者 | 失败后行为 |
|---|---|---|---|
| produced | Batch 通过格式/identity/sequence 校验，编码成功，boundary 已分配 | 顺序 Writer 的 `append` | 若写入失败，produced 可能大于 written；不再继续写 |
| written | 完整 BatchHeader + Records + BatchTrailer 全部被 sink 接受 | `append` 写入完成后 | 写失败/零进展/trailer 不完整：written 不推进，Poisoned |
| durable | `sync_durable` 调用 `FlushFileBuffers` 成功 | Writer 的 sync 路径 | sync 失败：durable 不推进，Poisoned |
| acknowledged | Owner 显式接受当前最新 durable boundary | Owner 的 `acknowledge` | ACK 失败不改变 durable；不重写文件 |

C2 的 produced 是“当前顺序 Writer 已接受并分配边界的批次末端”，不是 C3 的 queue admission。C3 引入队列后，queue 接收与 writer-side produced 必须分开表达；C2 不宣称 QueueFull 已存在。

## 5. Header / Batch / Trailer / Flush

- Header 由 C1 在 `JournalFile::create_new` 中完整写入并 `FlushFileBuffers`；只有 `JournalFile::ready()` 后才能开始 C2 Writer。
- 每个 Batch 由 Phase B `encode_journal_batch` 生成：
  - BatchHeader 208B；
  - Records；
  - BatchTrailer 64B（含 CRC）。
- `JournalWriter::append` 通过 `JournalFileSink::write` 完整写入 Header+Records+Trailer；只有全部接受后 written 才推进。
- `sync_durable` 在一次 `FlushFileBuffers` 中同步自上次 durable 以来所有完整 written Batch；不允许同步 partial Batch。
- durable 只能停在完整 BatchTrailer 的末端；不允许越过不完整尾部。
- `FlushFileBuffers` 成功只表示 OS 报告本次同步成功，不证明真实掉电安全。

## 6. Identity / epoch 绑定

C2-B 必须在 `JournalWriter` 构造时增加：

```text
writer.journal == header.journal
writer.writer_epoch == header.created_writer_epoch
header.created_writer_epoch != 0
```

现有 Phase B 只检查 journal 相等和 created epoch 非零，不足以绑定 epoch。C2-B 必须补齐 epoch 相等检查。

`JournalFile` 必须由调用方使用同一 `JournalFileHeader` 创建；`JournalFileSink` 构造要求 `file.ready()`。C2 不提供读取/猜测已有文件身份或 reopen 路径。

## 7. group commit

允许：

```text
append(batch1) -> written=1
append(batch2) -> written=2
sync_durable() -> durable=2
acknowledge(batch2, seq2) -> acknowledged=seq2
```

规则：

- `sync_durable` 同步所有当前 written 前缀；durable 直接推进到 `written_sequence`。
- written 可以大于 durable；durable 可以大于 acknowledged。
- 不得同步未完成 Batch；append 失败即 Poisoned，不执行 sync。
- 每个 Batch 单独 sync 也允许；group commit 只是减少 sync 次数，不改变边界归属。
- ACK 12 覆盖 1..12 的前提是 Writer 已证明 1..12 连续且 durable=12。

## 8. ACK 契约

ACK 使用已有 `JournalDurabilityAcknowledgement`：

```text
writer: JournalIdentity(journalId, writerEpoch)
batch:  JournalBatchNumber
durable_seq: JournalSequence
```

C2 采用最小、可审计的“最新 durable boundary”接受规则：

1. 先调用 `validate_shape()`；无效 → `InvalidAck`。
2. `ack.writer != config.writer` → `WrongWriter`。
3. 无 `last_durable` → `NotDurable`。
4. `ack.batch > last_durable.batch` 或 `ack.durable_seq > last_durable.last` → `FutureBoundary`。
5. `ack.batch == last_durable.batch` 但 `ack.durable_seq != last_durable.last` → `BoundaryMismatch`。
6. `ack.batch == last_durable.batch` 且 seq 精确匹配：
   - 首次接受，acknowledged 推进到该 boundary；
   - 重复 ACK 幂等，state 不变，`accepted=false`。
7. `ack.batch < last_durable.batch` 且 seq <= last_durable.last：
   - 视为较旧 ACK，幂等忽略，不改变 acknowledged；
   - Owner 应查询最新 durable 后重发最新 boundary。
8. `ack.batch < last_durable.batch` 且 seq > last_durable.last → `BoundaryMismatch`。

不持久化 ACK 记录；进程退出后 acknowledged 丢失。Phase D 可重建 durable，但不能自动恢复 ACK 或发送资格。C2 不实现发送资格。

## 9. Writer 状态

C2 保持：

- `Healthy`：append/sync/ack 可用。
- `Poisoned`：append/sync 拒绝；durable 冻结；ACK 仍可接受当前 durable boundary（仅补齐进程内接受状态）；不重试原尾部。
- `Exhausted`：append 返回 `CounterExhausted`；已 written 批次仍可 sync/ack；不 wrap。

C2 不单独引入 `AckStalled`/`Recovering`：

- ACK 滞后用 `durable > acknowledged` 表达；ACK 超时/门闩属于 Phase E。
- Recovery 属于 Phase D。
- 这避免在 C2 提前实现 gate/recovery 语义。

## 10. 故障矩阵

| 故障 | produced | written | durable | ack | Writer | 文件/后续 |
|---|---|---|---|---|---|---|
| 格式/identity/sequence 失败 | 不推进 | 不推进 | 不推进 | 不变 | Poisoned | 不写新 batch |
| encode 失败/allocation | 不推进 | 不推进 | 不推进 | 不变 | Poisoned | 无新字节 |
| sink 短写后完成 | 推进 | 推进 | 不变 | 不变 | Healthy | 完整 batch |
| 零进展耗尽 | 可能推进 | 不推进 | 不变 | 不变 | Poisoned | partial tail |
| sink 抛异常 | 可能推进 | 不推进 | 不变 | 不变 | Poisoned | partial tail |
| Batch 部分写入/Trailer 不完整 | 可能推进 | 不推进 | 不变 | 不变 | Poisoned | 不自动截断/重写 |
| 完整 batch 后 sync 失败 | 推进 | 推进 | 不推进 | 不变 | Poisoned | 完整 batch 可能残留，不可称 durable |
| sync seam 抛异常 | 推进 | 推进 | 不推进 | 不变 | Poisoned | 结果未知，不重试 |
| ACK 丢失 | 不变 | 不变 | 不变 | 不变 | Healthy/Poisoned | 不重写，查询 durable 后重发 |
| 旧 ACK | 不变 | 不变 | 不变 | 不变 | 不变 | 幂等忽略 |
| 未来/错 identity/epoch ACK | 不变 | 不变 | 不变 | 不变 | 不变 | 拒绝 |
| close 失败/未知 | 不变 | 不变 | 不变 | 不变 | 由 Owner 停止 | 不复用、不 reopen |
| counter exhausted | 最后一次推进 | 最后一次推进 | 可 sync | 可 ack | Exhausted | 不 wrap |

partial tail 的扫描、截断、恢复全部属于 Phase D；C2 不自动修复。

## 11. 生命周期与线程边界

C2 顺序 Writer：

```text
JournalFile::create_new -> ready
JournalFileSink sink(file)
JournalWriter writer(sink, config)
append -> sync_durable -> acknowledge
final sync -> file.close
```

- `JournalFile` 必须比 `JournalFileSink`/`JournalWriter` 活得更久，直到最终 sync/close。
- C2 不拥有 Writer 线程；所有调用顺序执行。
- C3 才引入 owner/writer 线程和 bounded queue；C3 必须保持 `ack <= durable <= written <= produced`，并明确 queue admission 与 produced 的关系。
- C2 不得把尚未实现的 queue admission/QueueFull 写成当前行为。

## 12. ADR 结论

V1.1 §12.1 与 ADR006 已覆盖连续前缀、cumulative ACK、durable 同步、Poisoned 和 `ack <= durable <= written <= produced`。C2 的 `JournalSyncSink`、`JournalFileSink`、epoch 绑定和 latest-durable ACK 是实现细节，不改变已批准架构。本轮不建议修改 ADR001–ADR010。

## 13. 风险与未实现

- `CloseUnknown` P2 风险沿用 C1：seam 在底层 close 前抛异常时可能放弃未关闭 HANDLE；C2 不宣称绝对无泄漏。
- 真实掉电安全未证明；Flush 成功只是 OS 报告。
- TSan 未执行；C2 无线程，ASan 不能替代 TSan。
- Recovery Scanner、RecoveryCertificate 未实现；C2 不生成 recovered prefix。
- BusinessEvent/Decision/Intent 完整 codec 未实现；C2 仍使用 Phase B 的合成/事务记录。
- 不建立交易发送资格；Phase E 才有 gate。
- C3 Writer 线程、bounded queue 未实现。

## 14. 结论

C2 的准确边界是：

```text
完整 Batch 写入 = written
成功 FlushFileBuffers = durable
Owner 显式接受最新 durable boundary = acknowledged
```

不把 write 当 durable，不把 flush 当掉电保证，不把 ACK 当持久化记录或发送资格。该设计可作为 C2-B 实施审批依据。
