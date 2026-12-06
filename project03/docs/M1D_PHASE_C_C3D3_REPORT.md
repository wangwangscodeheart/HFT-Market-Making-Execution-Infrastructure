# M1D Phase C C3-D3 Report: ACK Consistency, Concurrency, Exception Safety

日期：2026-12-06（Asia/Tokyo）。本轮只做 C3-D3（ACK 等价性、异常安全、跨线程交错、专项回归），未进入 C3-D4/E/Recovery/Dispatch Gate，未修改 C2/CMake，未 commit/push/reset/clean。

## 1. Git 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支 `main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- 工作树仅含 C3-C P1 修复（未提交）与本轮改动；`.idea/`、历史文档未动。

## 2. C2 / C3 ACK 等价性

C3 `JournalWorker::acknowledge`（`src/journal_worker.cpp:320-350`）按 C2 `JournalWriter::acknowledge`（`src/journal_writer.cpp:110-133`）的同一优先级实现：`WrongIdentity → WrongEpoch → InvalidBoundary(batch/seq=0) → NotDurable → FutureBoundary → InvalidBoundary(batch==latest 且 seq 不符) → Stale → Duplicate → Accepted`。C2 生产代码未改。

差分验证（同一 identity/header、同一 durable 状态、同一 ACK 序列，逐步比较 status 与 acknowledged）：

- `d3_ack_matches_c2_on_same_boundaries`：durable=batch2/last2，覆盖 Invalid/Future/Stale/Accepted/Duplicate、错 identity+stale、错 epoch+future。C2 与 C3 全步一致，最终 ack=2。
- `d3_ack_empty_durable_matches_c2`：无 durable 时 `(0,0)/(1,0)=Invalid`、`(1,1)/(2,2)=NotDurable`，两套一致。
- `d3_ack_after_fault_matches_c2_sync_failure`：C2 sync 失败 Poisoned(durable1) 与 C3 Faulted(durable1) 对 `(1,1)(1,1)(2,2)` 一致（Accepted/Duplicate/Future）。

## 3. Boundary 异常性质与 ACK 提交

`JournalBatchBoundary` 含 `std::string` writer identity，**拷贝可分配/可抛**，**移动不抛**（编译期 `static_assert`，`journal_worker.cpp:13-16`）。

`Accepted` 路径改为两阶段（`journal_worker.cpp:341-345`）：

1. `JournalBatchBoundary committed=*last_durable_;` —— 唯一可能抛异常的准备步骤；
2. `last_acknowledged_.emplace(std::move(committed));` —— nothrow move 提交；
3. 再写 `acknowledged_sequence_` 与 `snapshot_version_`。

因此：拷贝抛异常时 acknowledged/version/last_acknowledged 均不推进，不破坏上一次成功 ACK，不产生半发布 Snapshot，也不会被误判为 Accepted。`JournalWorkerAckResult` 为纯标量，构造不分配。未引入二阶段框架。

## 4. Snapshot version

- 初始 0；`admit` 仅 accepted 时 +1；append 发布与 sync 发布各 +1；Fault 与每个 phase 迁移 +1；`Accepted` ACK +1。
- 错误 ACK、Duplicate ACK **不推进**（`d3_snapshot_version_reject_and_duplicate` 断言基线与 `base+1`）。
- 语义明确：`snapshot_version` 是**核心前缀/生命周期变化标识**，不是 durable 事实证书；诊断字段（admission 计数、queue depth、in_flight、processed）显式不计入版本。uint64 单调自增，理论溢出不处理（实际不可达）。

## 5. ACK / Fault / Stop 交错（确定性）

- A/B Sync→publish 窗口与发布竞争：`d3_ack_vs_publish_race` 在 batch2 sync 成功但未发布时 ACK(2,2)=Future，发布后=Accepted；窗口内 snapshot 为 durable=1+last_durable=batch1，in_flight 保持 1。
- C ACK vs Fault：`d3_ack_vs_fault_no_deadlock` 并发 ACK(1,1)=Accepted，Worker Faulted、durable 保持 1，未 durable 的 ACK(2,2)=Future，无死锁。
- D ACK vs Stop：`d3_stop_preserves_durable_single_close` Stop 前后 durable boundary 一致，`close_calls==1`，Stop 后 ACK=Accepted，重复 Stop 不再关闭；`d2_stop_ack_concurrent` latch 并发无死锁。
- E Snapshot vs Publish：`d3_snapshot_invariants_under_publish_concurrency` 读者线程并发快照 50 批，断言 `last_durable->last==durable`、`last_written->last==written`、`ack<=durable<=written<=writer_produced<=admitted`、`admitted==admission.produced`，违规 0。
- F Admission vs Fault：`d3_admission_no_hole_after_fault` Faulted 后 admit 返回 Stopped/Poisoned、boundary 未消耗、produced 保持 1，无序号空洞；close-first 未回归。

## 6. 真实零 I/O

`d3_ack_zero_io_real_win32` 用 `Win32CountingIo`（真实 `CreateFileW/WriteFile/FlushFileBuffers/CloseHandle` 计数）跑真实文件：Stop 后 `closes==1`；连续 Accepted/Duplicate/Future ACK 后 `writes/flushes/closes` 全部不变；文件字节前后完全一致且等于 header+编码 batch；admission produced/in_flight/预算不变。证明 ACK 不 WriteFile、不 Flush、不改文件、不持久化、不释放 token、不授权发送。

## 7. 验证结果（真实退出码）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **532/532 PASS**；aggregate 530 cases / 0 failed / 95,723 assertions | `evidence-local/2026-12-06-m1d-c3d3/`（exit 0） |
| Release CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,725 assertions | `evidence-local/2026-12-06-m1d-c3d3-release/`（exit 0） |
| MSVC ASan CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,711 assertions；stderr 0 字节、无 ASan marker；`clang_rt.asan_dynamic-x86_64.dll` 依赖确认 | `evidence-local/2026-12-06-m1d-c3d3-asan/`（exit 0） |

专项计数：Worker 36/36（含 10 个 D3 与 death test）、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker Lifecycle death 1/1。/W4 /WX 零告警。TSan 未运行（MSVC 无可用 TSan）。

## 8. 残留风险

- **P0/P1：无。**
- **P2（既有，未改变）**：`stop_for` 超时后析构仍可能等待阻塞 OS I/O；无 self-join guard；测试 seam（含新增 sync→publish）位于生产 config 且默认空。
- **P3**：ACK 规则为 C2 等价实现复制，未抽共享 helper（本轮按要求不改 C2）；建议 C3-D4 评估无状态 helper。`snapshot_version` 为进程内标记，非 durable 证书。TSan 未执行。

## 9. SHA256 / 完整性

- V1.1：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`
- Debug/Release 源码清单 SHA256（相同源码）：`43674cc0561adc455e17d2a3ece44a08bcdf3f7fd30acfc768e5400bbdeaa3ef`

## 10. C3-D4 建议

ACK 在可见/已发布 durable 上保持与 C2 相同语义，异常提交一致，Fault/Stop/Publish 交错有确定性证据，真实零 I/O 成立。建议进入 C3-D4（需独立授权）。

**结论：PASS**（停止于 C3-D3，不自动进入 C3-D4）。
