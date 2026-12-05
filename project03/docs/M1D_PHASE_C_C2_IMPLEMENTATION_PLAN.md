# M1D Phase C C2 Implementation Plan

日期：2026-12-05（Asia/Tokyo）。本计划基于 `M1D_PHASE_C_C2_ARCHITECTURE.md`，只设计实施批次，不修改源码、测试或 CMake，不进入 C2-B。

## 1. 推荐批次

```text
C2-A 设计与接口审批（本文件）
→ C2-B JournalSyncSink / JournalFileSink / sync_durable / durable prefix
→ C2-C Owner ACK 身份与累计接受
→ C2-D 真实文件故障、进程退出、全量回归与验收
```

C2-B 不实现 ACK；C2-C 不实现 Writer 线程；C2-D 不实现 Recovery。每批独立暂停、独立验收。

## 2. C2-A：设计与接口审批

**状态：本轮完成。**

交付：

- `project03/docs/M1D_PHASE_C_C2_ARCHITECTURE.md`
- 本实施计划

**批准条件**

- 接受顺序 Writer 的 produced 语义；
- 接受 `JournalSyncSink` / `JournalFileSink` / `JournalWriter::sync_durable` 最小接口；
- 接受 latest-durable ACK 规则；
- 接受 C2 不引入 Writer 线程、AckStalled、Recovery、Dispatch Gate；
- 接受不修改 ADR001–ADR010。

## 3. C2-B：Sync sink 与 durable prefix

**目标**

让顺序 Writer 依靠真实 `JournalFile` 完成完整 Batch 写入后的 `FlushFileBuffers`，建立 `written -> durable`。

**文件范围**

- `include/p03/journal_writer.hpp`
- `src/journal_writer.cpp`
- 新增 `include/p03/journal_file_sink.hpp`
- 新增 `src/journal_file_sink.cpp`
- `tests/journal_writer_tests.cpp`
- 新增 `tests/journal_commit_tests.cpp`（可复用一个测试文件，避免重复）
- `project03/CMakeLists.txt`

**最小实现**

1. 新增 `JournalSyncResult`、`JournalSyncSink`。
2. 新增 `JournalFileSink`：
   - 构造要求 `JournalFile::ready()`；
   - `write` 调用 `JournalFile::write_all`；
   - `sync` 调用 `JournalFile::sync`；
   - 不拥有文件、不 close、不 reopen。
3. `JournalWriter` 增加 `JournalSyncSink&` 构造重载。
4. 增加 `sync_durable()`：
   - 只允许 Healthy/Exhausted；
   - `written <= durable` 时 no-op；
   - 有新 written 时调用一次 sink sync；
   - 成功：`durable_sequence=written_sequence`，`last_durable=last_written`；
   - 失败/异常：Poisoned，durable 冻结，written 保留。
5. `JournalWriterSnapshot` 增加 `durable_sequence`、`last_durable`。
6. `JournalWriter` 构造增加 `writer.writer_epoch == header.created_writer_epoch` 检查。
7. 保持 Phase B 的 `JournalSink&` 构造和 append/written 行为不变。

**正常路径测试**

- 真实 `JournalFile` header Ready → `JournalFileSink` → append → sync → durable 推进；
- 读回文件并用正式解码器验证 Batch；
- group commit：append 2–3 个 batch，一次 sync，durable 到最后一个 written；
- 每个 batch 单独 sync；
- written > durable 的中间快照；
- 无新 written 时 sync no-op；
- Exhausted 后最后一次 sync；
- Phase B 既有 `JournalSink` 测试全部保持。

**故障路径测试**

- `JournalFileSink::write` 收到 `JournalFile` 写失败；
- `JournalFileSink::sync` 返回 false；
- sync seam 抛异常；
- sync 失败后 Poisoned、durable 不推进、后续 append/sync 拒绝；
- partial batch/trailer 写入失败：written 不推进，durable/ack 不变；
- 文件未 Ready 构造 sink 失败；
- epoch 不匹配构造 Writer 失败；
- counter exhausted 后 sync 已 written 批次。

**验收**

- 不出现 durable > written；
- 不出现 sync 失败后 durable 推进；
- 不出现 partial trailer 被当 written；
- 不出现第二次编码器；
- Phase B/C1 回归通过；
- 真实文件字节可解码。

**停止条件**

C2-B 完成后暂停，提交源码差异、测试和证据；不自动进入 C2-C。

## 4. C2-C：Owner ACK

**目标**

在 durable prefix 上实现 Owner 显式、幂等、身份绑定的累计 ACK；ACK 不持久化、不授权发送。

**文件范围**

- `include/p03/journal_writer.hpp`
- `src/journal_writer.cpp`
- `tests/journal_commit_tests.cpp`
- Phase C 文档

**最小实现**

1. 新增 `JournalAckError`、`JournalAckResult`。
2. `JournalWriterSnapshot` 增加 `acknowledged_sequence`、`last_acknowledged`。
3. `acknowledge(const JournalDurabilityAcknowledgement&)`：
   - validate shape；
   - 校验 journal identity + writer epoch；
   - 无 durable → `NotDurable`；
   - batch/seq 超过 latest durable → `FutureBoundary`；
   - latest batch 但 seq 不匹配 → `BoundaryMismatch`；
   - 精确 latest durable → 首次接受/重复幂等；
   - 较旧 ACK → 幂等忽略，不改变 acknowledged；
   - Poisoned/Exhausted 下仍可接受当前 durable boundary，但不能推进 durable；
   - 不写文件、不产生 recovered、不授予发送资格。

**测试**

- 首次 ACK 成功；
- 重复 ACK 幂等；
- 旧 ACK 忽略；
- 旧 epoch/错 journal → `WrongWriter`；
- future batch/seq → `FutureBoundary`；
- latest batch + 错 seq → `BoundaryMismatch`；
- 未 sync 的 batch ACK → `NotDurable`/`FutureBoundary`；
- sync 后 ack 前丢失 → durable 保留，之后可 ACK；
- Poisoned 后 ACK 已 durable boundary；
- ack 永远不推进 durable；
- ACK 不持久化：重建 Writer/进程退出后 ack 归零，durable 文件事实不被误认为 ACK。

**验收**

- `acknowledged <= durable <= written <= produced` 恒成立；
- 无自动 ACK、无越权 ACK、无旧 epoch ACK；
- ACK 丢失不重写文件；
- 不引入发送资格或 gate。

**停止条件**

C2-C 完成后暂停；不进入 C2-D。

## 5. C2-D：真实文件故障与最终验收

**目标**

验证真实 Windows 文件、Batch/Trailer 边界、sync 失败、进程退出和 ACK 丢失；完成 C2 整体回归。

**文件范围**

- `tests/journal_commit_tests.cpp`
- 必要时新增 `tests/journal_commit_crash_probe.cpp`（复用 C1-C phase 协议）
- `project03/CMakeLists.txt`
- C2 报告/证据

**测试矩阵**

1. 真实文件：header durable → batch written → sync → durable → ack → close；读回解码。
2. group commit：多 batch 一次 sync；durable/ack 覆盖全部连续前缀。
3. 真实 partial batch：Header 完整、Records/Trailer 部分写入后失败；written 不推进。
4. Trailer 完整但 sync 失败：written 推进、durable 不推进、Poisoned。
5. sync 成功但 ACK 丢失：durable 保留，ack 滞后；可查询后重发。
6. 进程退出：
   - batch 写入前；
   - batch 完整写入后、sync 前；
   - sync 成功后、ACK 前；
   - ACK 后（ACK 丢失为进程内事实）。
7. 错误 identity/epoch/未来 ACK。
8. CloseFailed/CloseUnknown：停止写入，不复用。
9. CounterExhausted：最后一次 batch 可 sync/ack，不 wrap。
10. Debug/Release/ASan 全量；Worker death、Ingress、Phase B/C0、C1 回归。

**验收**

- 不出现 `ack > durable`、`durable > written`、`written > produced`；
- 不出现未完整 Trailer 被 written；
- 不出现 sync 失败后 durable 推进；
- 不出现 ACK 自动持久化或恢复；
- 不自动 reopen/repair/truncate；
- C2 不接入 Core/OMS/Risk/Funds/LocalDispatchGate；
- 证据包含真实文件字节、child exit 阶段、退出码、ASan 结果和 SHA256。

**停止条件**

C2-D 完成后立即停止，申请 C2 整体独立验收；不自动进入 C3。

## 6. 十个问题的直接回答

1. **C2 顺序 Writer 的 produced 语义？**
   `append` 通过格式/identity/sequence 校验并成功编码、分配 boundary 后的连续批次末端；不是 queue admission，不承诺 written/durable。

2. **written/durable/ack 的推进条件？**
   written：完整 Header+Records+Trailer 全部被 sink 接受；durable：对全部 written 连续前缀的 `FlushFileBuffers` 成功；ack：Owner 显式接受最新 durable boundary。

3. **Header、Batch、Trailer 与 Flush 的关系？**
   Header 由 C1 先完整写入并 sync；C2 只写完整 Batch（含 64B Trailer）；Flush 在完整 Batch 之后；partial Batch 不进入 durable。

4. **如何绑定 identity 和 writer epoch？**
   `writer.journal == header.journal` 且 `writer.writer_epoch == header.created_writer_epoch`；FileHeader 由同一 header 创建；不猜测旧文件身份。

5. **如何防止 ACK 越过 durable？**
   只接受精确匹配当前 `last_durable` 的 batch/seq；future 拒绝；旧 ACK 忽略；ack 只能设置为 durable boundary。

6. **短写、sync 失败、ACK 丢失如何处理？**
   短写继续，零进展耗尽/写失败/trailer 不完整 → Poisoned，written 不推进；sync 失败 → Poisoned，durable 冻结；ACK 丢失 → durable 保留，查询后重发，不重写。

7. **如何保持 Phase B/C1 兼容？**
   保留 `JournalSink` 和 Phase B Writer 行为；新增 `JournalSyncSink`/`JournalFileSink` 与可选构造；继续使用唯一 Batch 编码器；不修改 C1 文件头/close 语义。

8. **是否需要修改现有 ADR？**
   不需要。V1.1 §12.1 与 ADR006 已覆盖连续前缀、cumulative ACK、Poisoned 和 `ack <= durable <= written <= produced`。

9. **如何拆分实施与独立验收？**
   C2-B sync/durable；C2-C ACK；C2-D 真实故障与全量验收。每批独立暂停、独立验收。

10. **是否建议正式授权 C2-B 实施？**
   建议在批准本设计后授权 C2-B；不自动授权 C2-C/C2-D。

## 7. 风险

- `CloseUnknown` P2 沿用 C1；不宣称绝对无泄漏。
- 真实掉电、进程崩溃恢复、目录持久化未验证。
- TSan 未执行；C2 无线程。
- Recovery Scanner / RecoveryCertificate / JournaledDispatchGate / 发送资格未实现。
- BusinessEvent/Decision/Intent 完整 codec 未实现。
- C3 Writer 线程与 bounded queue 未实现；C2 不宣称 QueueFull。

## 8. 结论

C2 设计满足当前 V1.1/ADR 的连续提交前缀要求，且保持 Phase B/C1 兼容。推荐批准 C2-A，并授权 C2-B 实施；C2-C/C2-D 继续分批审批。
