# M1D Phase C C3-D2 Report: Published Durable Snapshot + Owner ACK

日期：2026-12-06（Asia/Tokyo）。本轮只实施 C3-D2（复合 Snapshot、完整 boundary、Owner ACK 最小状态机），未进入 C3-D3/D4/E，未修改 C2/JournalFile/CMake，未 commit/push/reset/clean。

## 1. Git 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`

## 2. 修改文件

- `project03/include/p03/journal_worker.hpp`（新增 snapshot 字段、ACK 结果/接口、config seam、成员）
- `project03/src/journal_worker.cpp`（admit 线性化、boundary 发布、ACK、version、sync→publish seam）
- `project03/tests/journal_worker_tests.cpp`（9 个 D2 确定性用例、FakeIo 可注入写入失败、Gate 汇合）
- `project03/docs/M1D_PHASE_C_C3D2_REPORT.md`（本报告）
- `project03/evidence-local/2026-12-06-m1d-c3d2/`（官方 Debug 证据，`run-status.json` = completed, exit 0）

`journal_worker_death_probe.cpp` / `journal_worker_death_test.cpp` 的未提交修改来自此前 C3-C P1 修复，本轮未改动。CMake 未改动（测试名由 `TEST_CASE` 自动注册）。

## 3. Snapshot 字段

`JournalWorkerSnapshot`（append-only，保留既有字段名）：`state`、`admission`、`writer_produced`、`written`、`durable`、`processed_batches`、`max_in_flight`、`fault`、`phase`、`snapshot_version`、`identity`、`admitted_sequence`、`acknowledged_sequence`、`last_written`、`last_durable`、`last_acknowledged`。

- `admitted_sequence` 直接取自 `admission.produced_sequence`（同一 state 临界区内读取），不设第二套 admitted 事实源。
- `last_written / last_durable / last_acknowledged` 均为完整 `JournalBatchBoundary`（writer identity、epoch、batch、first/last/previous_last），非裸 sequence。
- 复合读取在单一 `state_mutex_` 内完成（`journal_worker.cpp:290-312`）；`last_*` 与对应 sequence 同版本，无悬空引用。

## 4. Published durable 契约

- `journal_worker.cpp:229-234`：append 成功后发布 `produced/written/last_written`，durable 保持旧值。
- `journal_worker.cpp:242-248`：`sync_durable` 成功后才发布 `durable/last_durable`。
- append/sync 失败仅 `fail_closed`，不发布新 written/durable；fault 不改写旧 durable。
- final sync no-op 不制造新 durable；fault/stop 不回退已发布 durable。
- sync 成功但尚未发布 window 由 `before_durable_publish_hook`（`journal_worker.hpp:35`）确定呈现；此时 ACK 只看到旧 published durable（未发布即 NotDurable/Future）。

不变量（由 writer snapshot 单次拷贝 + 单 Writer 顺序保证）：`acknowledged <= durable <= written <= writer_produced <= admitted`。

## 5. Owner ACK 结果分类

`JournalWorker::acknowledge`（`journal_worker.cpp:313-338`）复用 C2 优先级语义，仅读取 `last_durable_`：

`WrongIdentity` → `WrongEpoch` → `InvalidBoundary`(batch/seq=0) → `NotDurable` → `FutureBoundary` → `InvalidBoundary`(batch==latest 但 seq 不符) → `Stale` → `Duplicate` → `Accepted`。

- ACK 不调用 `JournalWriter::acknowledge`，无 WriteFile/Flush/持久化/发送资格。
- 只确认完整、已发布、身份正确的 latest durable；重复幂等，不回退。
- Faulted/Stopped 后仍可确认此前已发布 durable（`d2_ack_after_fault_*`、`d2_ack_does_zero_io_after_stop`）。

## 6. 锁顺序

固定 `state_mutex_ -> Admission mutex -> BoundedQueue mutex`：

- `admit` 在 `state_mutex_` 内完成 `admission_.admit` 与 version 更新，检查与操作原子化（无 TOCTOU）。
- `snapshot`：state → admission（`journal_worker.cpp:292-309`）。
- Worker `complete_item`：先 `admission_.complete` 释放 admission，再取 state（`journal_worker.cpp:211-219`）。
- `fail_closed`：先 `admission_.close`，再取 state 置 Fault（close-first 未改变）。
- ACK 仅持 state；stop 的 state 临界区与 admission close 分离；无反向嵌套、无锁内文件 I/O（sync 不持 state）。

## 7. 确定性交错测试（9 个，全部通过）

`d2_initial_snapshot`、`d2_admit_advances_only_admitted`（admit 后 admitted=1，written/durable=0，ACK=NotDurable）、`d2_ack_classification`（WrongIdentity/WrongEpoch/Invalid/Future/Stale/Accepted/Duplicate）、`d2_multi_record_boundary`（first=1/last=2 全字段，batch 内 seq 不符=InvalidBoundary）、`d2_ack_follows_published_durable_window`（sync 已成功但未发布时 ACK=NotDurable，发布后 Accepted）、`d2_ack_after_fault_uses_published_durable`（Faulted 后旧 durable Accepted、未 durable Future）、`d2_ack_does_zero_io_after_stop`（ACK 前后 writes/flushes 不变）、`d2_stop_ack_concurrent`（latch 并发无死锁，ACK=Accepted）、`d2_snapshot_version_monotonic`。

原有 `written_published_before_sync_durable` 扩展为校验完整 `last_written` boundary。全部使用 latch/Gate/可注入 I/O，不依赖随机压力。

## 8. Debug 实际结果

- 官方证据 `2026-12-06-m1d-c3d2`：`ctest` **522/522 PASS**；`p03_tests` aggregate **520 cases / 0 failed / 95,496 assertions**；`run-status.json` state=completed, exit 0。
- 临时独立构建（/W4 /WX）同样编译零告警，`ctest` 522/522，worker 子集 26/26（含 death test）。
- 覆盖：Worker、Admission、C2 Durable/ACK、C1 JournalFile、M1C Queue/Worker death、Adapter Ingress、Debug 全量。

## 9. 未执行

- Release 全量、ASan 全量按任务书留待 C3-D3/D4，本轮**未执行**。
- TSan **未执行**（本机 MSVC 无可用 TSan 运行）。

## 10. 剩余风险

- **P3**：ACK 判定逻辑为与 C2 等价的实现复制（未提取共享 helper，避免改动已验收 C2）；存在两处规则分叉风险，建议 C3-D3 抽无状态 helper。
- **P3**：`last_acknowledged_` 的 boundary 拷贝可能 `bad_alloc`（与 C2 `acknowledge` 同性质），属 OOM 边界，未特殊处理。
- **P3**：`stop_for` 超时后析构仍可能等待阻塞 OS I/O；无 self-join guard；测试 seam 位于生产 config（均为既有 P2/P3，未改变）。
- `snapshot_version` 为 uint64 单调自增，理论溢出不处理（实际不可达）。

## 11. C3-D3 条件

满足：复合 snapshot 原子、durable 仅成功 sync 发布、Owner ACK 仅确认已发布完整 boundary 且零 I/O、Fault/Stop 不回退/不伪造 durable、锁序无反向嵌套。具备进入 C3-D3 实施条件（需独立授权）。

**结论：PASS**（停止于 C3-D2，不自动进入 C3-D3/D4）。
