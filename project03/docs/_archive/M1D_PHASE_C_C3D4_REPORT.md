# M1D Phase C C3-D4 Report: Final Regression & C3-D Acceptance Readiness

日期：2026-12-06（Asia/Tokyo）。本轮为只读源码审查 + 独立全量重跑；未修改生产源码、C2、JournalFile、CMake、V1.1 或 ADR，未 commit/push/reset/clean。未进入 C3-E/C4/Recovery/Dispatch Gate。

## 1. Git 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`；分支 `main`
- HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- 工作树仅含 C3-C P1 修复与 C3-D2/D3 改动（未提交）；protected 路径（C2 Wr/Admission/File、Core/OMS/Risk/Funds、V1.1、ADR、CMake）**tracked diff 为空**。

## 2. 独立源码审查结论

- 单 Writer：`JournalFile/JournalFileSink/JournalWriter` 仅 Worker 访问；Owner 只经 `admit/snapshot/acknowledge/stop`。
- 前缀单调：`acknowledged <= durable <= written <= writer_produced <= admitted`。admit 只推进 admitted；append 成功推进 written；sync 成功推进 durable；ACK 只推进 acknowledged。
- 复合 Snapshot：`snapshot()` 在单一 `state_mutex_` 内读取全部核心字段并组合 admission snapshot（`journal_worker.cpp:297-319`），Boundary 与 sequence 同版本；`admitted_sequence` 直接取 admission produced，无第二事实源。
- Fault close-first 未被 D2/D3 破坏：`fail_closed` 先 `admission_.close()` 再置 Faulted（`journal_worker.cpp:96-108`），`admit` 在 state 锁内完成 admission（`:69-80`），Faulted 可见后不存在成功 Admission。
- 锁序 `state → admission → queue`：`admit`/`snapshot` 正向嵌套；`complete_item` 先释放 admission 再取 state；`fail_closed`/`begin_stop` 不持 admission 取 state；ACK 仅持 state，无文件 I/O。未发现反向嵌套、UAF、重复 join/close；未观察 fault 仍 fail-stop（death test 3 场景）。

## 3. Snapshot / Boundary 一致性

- 正常路径 `last_written->last==written`、`last_durable->last==durable`，50 批并发读者不变量违规 0（`d3_snapshot_invariants_under_publish_concurrency`）。
- sync→publish 窗口内 shared durable 未推进，ACK 返回 Future/NotDurable；发布后 Accepted（`d3_ack_vs_publish_race`）。
- 未发现虚假 durable：append/sync 失败路径只 fail-closed，不发布新 written/durable；Fault/Stop 不回退。
- **P3（本轮独立发现，未改源码）**：`publish_writer_locked`（`journal_worker.cpp:81-88`）逐字段赋值。`JournalBatchBoundary` 含 `std::string`，拷贝可抛；若 `last_written_/last_durable_` 赋值在 `durable_` 已写入后抛 `bad_alloc`，可能留下 `durable_` 推进而 `last_durable_` 仍旧版本的快照分叉。该路径随即 fail-closed，ACK 对新 durable 返回 Future（拒绝），**不产生虚假 durable、不产生 ACK 越界**；仅 OOM 可达、无注入 seam。建议后续按 ACK 同样的 prepare/commit 两阶段加固（不阻塞本次验收）。

## 4. ACK 语义（与 C2 等价）

`JournalWorker::acknowledge`（`journal_worker.cpp:320-347`）与 C2 同优先级：`WrongIdentity → WrongEpoch → InvalidBoundary(0) → NotDurable → FutureBoundary → InvalidBoundary(batch==latest,seq 不符) → Stale → Duplicate → Accepted`。

- 差分验证：durable=2、空 durable、Poisoned/Faulted(durable1) 三组状态下，C2 与 C3 逐步 status/acknowledged 完全一致（`d3_ack_matches_c2_*`）。
- Duplicate：`last_acknowledged_` 是完整 boundary 拷贝，按 ACK 可表达的 `writer(identity+epoch)+batch+durable_seq` 精确匹配；Stale 仅返回、无副作用、不回退；Poisoned/Faulted/Stopped 后仍可确认旧 durable，未 durable 拒绝。
- ACK 不调用 `JournalWriter::acknowledge`（源码 0 处）、不写文件/不 Flush/不持久化/不授予发送资格；不改 produced/written/durable、不改 admission 预算/in-flight（真实 Win32 测试断言）。

## 5. Exception Safety

- 类型事实：`JournalBatchBoundary` copy 可抛（含 `std::string`），move 为 nothrow（`static_assert`，`journal_worker.cpp:13-16`）。
- ACK `Accepted`：先本地 `committed=*last_durable_`（唯一可抛），再 nothrow `emplace(move)`，最后写 `acknowledged_sequence_` 与 `snapshot_version_`（`:341-347`）。成功三者一并提交；拷贝抛异常时均不推进、不破坏上次 ACK、不产生 Accepted/半发布。
- 未发现 ACK 旧路径的 `acknowledged` 提前推进；OOM 边界由类型证据给出，无注入 seam。

## 6. Fault / Stop 交错

- ACK vs Publish、ACK vs Faulted、ACK vs Stop、Snapshot vs Publish、Admission vs Fault、Admission vs Stop、Stop vs FinalSync/Close、Repeated ACK 均有确定性用例或源码线序证据，全绿。
- Stop 前后 durable 不变、`close_calls==1`、重复 Stop 不重复关闭；ACK 不改变 Stop 结果；Fault 后旧 durable ACK=Accepted、未 durable=Future；Admission 在 Faulted 后返回 Stopped/Poisoned 且不消耗 boundary（无序号空洞）。

## 7. 真实文件与零 I/O

`d3_ack_zero_io_real_win32` 使用真实 Win32 `CreateFileW/WriteFile/FlushFileBuffers/CloseHandle` 计数：Accepted/Duplicate/Future 前后 writes/flushes 不增加、文件字节不变、不生成新记录、`closes==1`、identity/epoch 正确、File 状态不变。ACK 不可被宣称为持久化恢复凭证。

## 8. 验证结果（本轮独立重跑，真实退出码）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **532/532 PASS**；aggregate 530 cases / 0 failed / 95,711 assertions | `evidence-local/2026-12-06-m1d-c3d4/`（exit 0） |
| Release CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,725 assertions | `evidence-local/2026-12-06-m1d-c3d4-release/`（exit 0） |
| MSVC ASan CTest | **532/532 PASS**；aggregate 530 / 0 failed / 95,709 assertions；stderr 0 字节、无 ASan marker；依赖 `clang_rt.asan_dynamic-x86_64.dll` | `evidence-local/2026-12-06-m1d-c3d4-asan/`（exit 0） |

专项（fresh）：Worker 36/36、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker death 1/1。/W4 /WX 零告警。TSan 未执行（MSVC 无可用 TSan，如实记录）。

## 9. SHA256

- V1.1：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`
- ADR006：`6E16EA07914CDFACABDAF9E42358468C3BC41DA48563C8E02F8B21143D8AF2E3`（ADR001–010 无 tracked diff）
- Debug/Release 源码清单（同源）：`43674cc0561adc455e17d2a3ece44a08bcdf3f7fd30acfc768e5400bbdeaa3ef`（与 C3-D3 一致，证明 D3→D4 无源码漂移）

## 10. 缺陷分级

- **P0/P1：无。**
- **P2（既有）**：`stop_for` 超时析构可能等待阻塞 OS I/O；无 self-join guard；测试 seam（含 sync→publish）在生产 config 且默认空。
- **P3**：
  1. 上述 `publish_writer_locked` OOM 部分发布分叉（fail-closed、保守、无虚假 durable/ACK 越界）。
  2. ACK 规则为 C2 等价实现复制，未抽共享 helper（本轮未改 C2）；建议后续评估。
  3. `snapshot_version` 为进程内核心前缀/生命周期标记，非 durable 证书；uint64 溢出不处理。
  4. Completion-token failure / FinalSync failure / CounterExhausted(worker 级) / ACK copy OOM 无独立注入：分别为不可达（单 in-flight 单次 complete；per-batch sync 使 FinalSync no-op；uint64 max）或仅类型级证据，未声称已测试。

## 11. 结论

跨线程 Durable、Snapshot 与 Owner ACK 在正常、故障、Stop、并发与真实 I/O 场景下保持同一套可信事实；Boundary 与 sequence 正常路径一致；ACK 不越界、不伪造、不持久化、不授权发送。**具备 C3-D 最终独立验收条件。**

**PASS**（D4 PASS 不自动封板 C3-D，不授权 C3-E；停止等待下一阶段授权）。
