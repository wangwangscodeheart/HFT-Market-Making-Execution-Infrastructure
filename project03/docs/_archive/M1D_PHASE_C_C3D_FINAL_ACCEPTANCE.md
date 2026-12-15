# M1D Phase C C3-D Final Independent Acceptance

日期：2026-12-06（Asia/Tokyo）。本轮只读审查、独立全量重跑、证据核对；未修改生产源码/测试/CMake/C2/Admission/JournalFile/V1.1/ADR/Core/OMS/Risk/Funds，未 commit/push/reset/clean，未进入 C3-E/C4/Recovery/Dispatch Gate。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`；分支 `main`
- HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- 工作树：C3-C P1 修复 + C3-D2/D3 改动未提交；`.idea/` 与历史文档未跟踪。
- Protected 路径（C2 Writer/Admission/File、Core/OMS/Risk/Funds、CMake、V1.1、ADR）**tracked diff 为空**。
- V1.1 SHA256 `95EDF4…7E2AF` 匹配；ADR006 `6E16EA…AF2E3`；源码清单 Debug/Release 同源 `43674cc0…aa3ef`（与 D3/D4 一致，无漂移）。

## 2. 独立源码核查（正常路径）

- 前缀 `acknowledged <= durable <= written <= writer_produced <= admitted` 单调，且 Boundary 与 sequence 在**正常提交**下同版本。
- `admit` 在 state 锁内原子完成 admission；append 成功发布 written，sync 成功发布 durable，ACK 只推进 acknowledged。
- `snapshot()` 单 `state_mutex_` 组合全部核心字段 + admission snapshot；`admitted_sequence` 取 admission produced，无第二事实源。
- Fault close-first 未被 D2/D3 破坏：`fail_closed` 先关 Admission 再置 Faulted（`journal_worker.cpp:96-108`）。
- 锁序 `state → admission → queue` 正向；complete 先释放 admission 再取 state；ACK 仅持 state；无反向嵌套、UAF、重复 join/close；未观察 fault 仍 fail-stop（death test 3/3）。
- Owner ACK 与 C2 同优先级/同语义：`WrongIdentity → WrongEpoch → InvalidBoundary → NotDurable → FutureBoundary → InvalidBoundary → Stale → Duplicate → Accepted`；差分测试三组状态逐步一致；不调用 `JournalWriter::acknowledge`、零真实 Win32 I/O、不改文件/预算/token；ACK 采用 prepare→nothrow commit，成功三者一并提交、失败不推进。

## 3. 最高优先级：publish_writer_locked 部分发布（独立复验）

源码 `journal_worker.cpp:81-88`（真实行号）：

```cpp
writer_produced_=snapshot.produced_sequence;  // uint64, noexcept
written_=snapshot.written_sequence;           // uint64, noexcept
durable_=snapshot.durable_sequence;           // uint64, noexcept
last_written_=snapshot.last_written;          // optional<JournalBatchBoundary> 拷贝：可分配/可抛
last_durable_=snapshot.last_durable;          // 同上
++snapshot_version_;                          // uint64, noexcept
```

独立验证结论：

1. 赋值顺序如上；标量先写，Boundary 后写，version 最后。
2. 标量与 version noexcept；Boundary 为 `std::optional<JournalBatchBoundary>`。
3. `JournalBatchBoundary` 含 `std::string`，copy 可抛 `bad_alloc`；编译期探针确认 copy **非 nothrow**、move 与 `optional` move **nothrow**。
4. 两个 Boundary 赋值均在 `state_mutex_` 临界区内执行。
5. 异常时已写入的 `writer_produced_/written_/durable_` 保留，`last_written_/last_durable_` 停留在旧值，version 不增。
6. 异常由 `run()` 的 per-item `catch(...)`（`:265-269`）接收。
7. 必然进入 `fail_closed`，随后 Worker 退出（不再有后续 publish），因此**不会自愈**。
8. Faulted 后 `snapshot()` 仍可读取该不一致组合（例如 sync 发布时 `durable_=N` 但 `last_durable_` 仍为 batch N-1；append 发布时 `written_=N` 但 `last_written_` 仍旧）。
9. `snapshot()` 会返回 sequence 与 Boundary 不匹配的组合，违反“Boundary 与 sequence 同版本”的复合 Snapshot 不变量。
10. Owner ACK 对新 durable N 返回 `FutureBoundary`（因 `N > last_durable.batch`），旧 durable 仍可按契约确认；**无虚假 durable、无 ACK 越界**。
11. 无后续 publish 修复路径（已 Faulted/退出）。
12. 已发布的旧 durable 前缀本身仍真实可信；被破坏的是“新 durable/written 数值与其 Boundary 的联合一致性”。

**契约判定**：C3-D1 与最终验收标准要求“已发布的 Durable Sequence、完整 Boundary、ACK 状态与 Snapshot Version 形成一致、可信且**异常安全**的状态，不能依赖后续 Faulted 掩盖已发布的部分状态”。该路径在分配失败（本代码库明确建模 `bad_alloc` 故障）时可达，产生**可观察的复合 Snapshot 分叉**，因此**违反批准契约**，不能降级为 P3。

## 4. 缺陷分级

### P0

无（无虚假 durable、无 ACK 越界、无 Journal 数据破坏、无发送资格）。

### P1（封板阻断）

- **P1-1 `publish_writer_locked` 非异常安全的部分发布**：Boundary 拷贝抛 `bad_alloc` 时，标量前缀已推进而完整 Boundary/version 未同步，Faulted 后 `snapshot()` 暴露 sequence↔Boundary 分叉。可观察、可达（分配失败）、违反正式复合 Snapshot 一致性契约。仅按旧 durable 可确认，故不升为 P0，但按最终验收标准必须在封板前修复。

**最小修复方案（本轮未实施，等待单独授权）**：采用与 ACK 相同的 prepare→nothrow commit——

```cpp
void JournalWorker::publish_writer_locked(const JournalWriterSnapshot& snapshot) {
    std::optional<JournalBatchBoundary> next_written=snapshot.last_written;   // 可抛，未改共享状态
    std::optional<JournalBatchBoundary> next_durable=snapshot.last_durable;   // 可抛，未改共享状态
    writer_produced_=snapshot.produced_sequence;
    written_=snapshot.written_sequence;
    durable_=snapshot.durable_sequence;
    last_written_=std::move(next_written);   // nothrow（探针证明）
    last_durable_=std::move(next_durable);   // nothrow
    ++snapshot_version_;
}
```

修复后需重跑全量矩阵，并（如可注入）补一个 publish 异常 seam 测试；否则至少保留类型级证明。

### P2（既有，非新发现）

- `stop_for` 超时后析构可能等待阻塞 OS I/O；无 self-join guard；测试 seam（含 sync→publish）位于生产 config 且默认空。

### P3

- C2/C3 ACK 规则重复（未抽共享 helper，本轮不改 C2）。
- `snapshot_version` 为进程内核心前缀/生命周期标记，非 durable 证书；uint64 溢出不处理。
- Completion-token failure / FinalSync failure / CounterExhausted(worker 级) / ACK copy OOM 为不可达或仅类型级证明，未声称已测；TSan 未执行（MSVC 无可用 TSan）。

## 5. 独立验证矩阵（本轮真实执行）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,721 assertions | `evidence-local/2026-12-06-m1d-c3d-final/`（exit 0） |
| Release CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,725 assertions | `evidence-local/2026-12-06-m1d-c3d-final-release/`（exit 0） |
| MSVC ASan CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,709 assertions；stderr 0 字节、无 ASan marker；依赖 `clang_rt.asan_dynamic-x86_64.dll` | `evidence-local/2026-12-06-m1d-c3d-final-asan/`（exit 0） |

专项：Worker 36/36、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker death 1/1。/W4 /WX 零告警。

## 6. 最终回答

1. C3-D1 契约是否完整落实？**功能与并发路径完整；异常安全维度未完整**（P1-1）。
2. Snapshot 是否真正具备异常安全一致性？**否**；读路径与 ACK 安全，publish 提交路径不安全。
3. 部分发布是否可达？**是**，在 Boundary copy 分配失败时。
4. 是否违反批准契约？**是**（复合 Snapshot/Boundary-sequence 一致性、异常安全、不得依赖 Faulted 掩盖）。
5. 定级？**P1（封板阻断）**；非 P0（无虚假 durable/ACK 越界）。
6. 是否需封板前修复？**是**（最小两阶段提交，等待单独授权）。
7. Owner ACK 是否与 C2 等价？**是**（语义、优先级、差分、零 I/O、ACK 异常安全）。
8. 锁顺序与生命周期是否安全？**是**（state→admission→queue；close-first；单 join/close；无 UAF/ABBA）。
9. 是否还有其他 P0/P1？**无**。
10. 是否建议 C3-D 正式封板？**暂不建议**；修复 P1-1 并复验后再封板。
11. 是否具备进入 C3-E 的条件？**否**；需先关闭 P1-1 并完成封板。

**结论：CONDITIONAL PASS**（D3/D4 全绿不改变该结论；P1-1 为可达的复合 Snapshot 异常安全缺陷，封板前必须修复并复验）。
