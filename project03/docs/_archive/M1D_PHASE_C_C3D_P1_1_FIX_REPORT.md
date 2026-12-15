# M1D Phase C C3-D P1-1 Fix Report: Atomic Published Snapshot

日期：2026-12-06（Asia/Tokyo）。本轮仅修复 C3-D 唯一封板阻断项 P1-1（`publish_writer` 部分发布），增加确定性注入测试并全量回归；未进入 C3-E/Recovery/Dispatch Gate，未 commit/push/reset/clean。

## 1. Git 基线与工作区

- 仓库：`D:\HFT Market Making & Execution Infrastructure`；分支 `main`
- HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- 本轮修改：`project03/include/p03/journal_worker.hpp`、`project03/src/journal_worker.cpp`、`project03/tests/journal_worker_tests.cpp`（death probe/test 的未提交改动为 C3-C P1 历史成果，本轮未动）。
- protected tracked diff 为空：C2 `journal_writer/admission/file`、Core/OMS/Risk/Funds、CMake、V1.1、ADR001–010。

## 2. 旧代码异常路径证据

旧 `publish_writer_locked`（`journal_worker.cpp`，调用方持 `state_mutex_`）顺序：标量 `writer_produced_/written_/durable_` → `last_written_` 拷贝 → `last_durable_` 拷贝 → `version`。Boundary 含 `std::string`，拷贝可抛 `std::bad_alloc`；一旦抛异常，已写标量不回滚，`snapshot()` 在 Faulted 后可观察到 sequence 与 Boundary 不一致（例如 `durable_=N` 而 `last_durable_` 仍为 N-1）。

## 3. 红灯复现（确定性）

新增最小 seam `publish_prepare_hook(unsigned)`：在 prepare 阶段、**不持 state 锁**处调用；生产默认空。测试在**旧顺序**下用该 seam 在第 N 次 prepare 抛 `std::bad_alloc`，复现旧问题：

- `throw_on=1`：append publish 第一个 Boundary prepare 失败 → 红：`written_=1` 但 `last_written_` 为空（测试 `journal_worker_tests.cpp:256` 失败）。
- `throw_on=2`：append publish 第二个 prepare 失败 → 红：`written_=1`（`journal_worker_tests.cpp:285` 失败）。
- `throw_on=3/4`：sync publish prepare 失败 → 红：`durable_=1` 但 `last_durable_` 为空（`:260` 失败）。
- `throw_on=7`（batch1 成功后再让 batch2 sync prepare 失败）→ 红：`durable_=2`，破坏旧 durable=1 的已发布视图（`:1107` 失败）。

红灯结果：**5/6 failed**（1 个 noop 正常路径通过），日志 `evidence-local/2026-12-06-m1d-c3d-p1-1/red-p1-1.log`（exit 8）。

## 4. prepare → nothrow commit 修改

`journal_worker.cpp:86-99`（真实实现）：

```cpp
void JournalWorker::publish_writer(const JournalWriterSnapshot& snapshot) {
    // Prepare: all possibly-throwing work, with no state lock and no shared mutation.
    if(publish_prepare_hook_)publish_prepare_hook_(0);
    std::optional<JournalBatchBoundary> next_written=snapshot.last_written;
    if(publish_prepare_hook_)publish_prepare_hook_(1);
    std::optional<JournalBatchBoundary> next_durable=snapshot.last_durable;
    // Commit: nothrow moves and scalar stores under the state lock.
    std::lock_guard lock(state_mutex_);
    writer_produced_=snapshot.produced_sequence;
    written_=snapshot.written_sequence;
    durable_=snapshot.durable_sequence;
    last_written_=std::move(next_written);
    last_durable_=std::move(next_durable);
    ++snapshot_version_;
    state_cv_.notify_all();
}
```

调用点（`:249-252`、`:261-264`）改为 `publish_writer(writer_.snapshot())`，不再由调用方持锁。prepare 失败时共享 state 零修改，异常原样进入既有 per-item `catch` → `fail_closed`，version 不被该 publish 推进。

## 5. noexcept 类型证明

- `static_assert(std::is_nothrow_move_constructible_v<JournalBatchBoundary>)`
- `static_assert(std::is_nothrow_move_assignable_v<JournalBatchBoundary>)`
- `static_assert(std::is_nothrow_move_constructible_v<std::optional<JournalBatchBoundary>>)`
- `static_assert(std::is_nothrow_move_assignable_v<std::optional<JournalBatchBoundary>>)`

独立编译探针（外部临时文件）确认：Boundary copy 非 nothrow（可分配/可抛），Boundary move 与 `optional<Boundary>` move 均 nothrow。commit 阶段仅含标量写、上述 nothrow move、`notify_all`，不抛异常。

## 6. 故障前后 Snapshot 对比（绿）

| 注入 | 旧（红） | 新（绿） |
|---|---|---|
| append 第一个 prepare 失败 | written=1，last_written 空，不一致 | written=0，无 Boundary，一致 |
| append 第二个 prepare 失败 | written=1（提前发布） | written=0，无 Boundary |
| sync prepare 失败 | durable=1，last_durable 空，不一致 | written=1，durable=0，last_durable 空，一致 |
| 已有 durable=1 后 sync 失败 | durable=2，last_durable=batch1，不一致 | durable=1，last_durable=batch1，一致 |

绿测断言：前缀单调、`last_written->last==written`、`last_durable->last==durable`、`ack<=durable`、`admitted==admission.produced`；失败 publish 不推进 version（仅 append 成功与 Fault 各自 +1）。

## 7. ACK 与 fail-closed 验证

- 无 durable 时 ACK(1,1)/(2,2)=NotDurable；不自动推进 acknowledged。
- 已有 durable=1 时，sync prepare 失败后 ACK(1,1)=Accepted、重复=Duplicate、ACK(2,2)=FutureBoundary；durable 保持 1。
- `fail_closed`：Admission 先关闭，随后 Faulted；后续 `admit` 返回 Stopped/Poisoned、`boundary_consumed=false`、produced 不变（无空洞）。
- 原始 `std::bad_alloc` 经 `worker_exception_` 保留，`stop()` 可观察；未观察 fault 的 fail-stop death test 仍通过。ACK 未改，仍不调用 Writer、零 I/O。

## 8. 真实执行结果

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **538/538 PASS**；aggregate 536 / 0 failed / 95,908 | `evidence-local/2026-12-06-m1d-c3d-p1-1-debug/`（exit 0） |
| Release CTest | **538/538 PASS**；aggregate 536 / 0 failed / 95,912 | `evidence-local/2026-12-06-m1d-c3d-p1-1-release/`（exit 0） |
| MSVC ASan CTest | **538/538 PASS**；aggregate 536 / 0 failed / 95,902；stderr 0、无 ASan marker；依赖 `clang_rt.asan_dynamic-x86_64.dll` | `evidence-local/2026-12-06-m1d-c3d-p1-1-asan/`（exit 0） |

专项：P1-1 6/6、Worker 42/42、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker death 1/1；/W4 /WX 零告警。TSan 未运行（MSVC 无可用 TSan）。

## 9. 未改动的受保护模块

C2 JournalWriter、JournalAdmissionQueue、JournalFile、CMake、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1、ADR001–010、PROJECT 01 均无 tracked diff。

## 10. P1-1 是否消除

是。prepare 阶段承担全部可抛工作且不触碰共享状态；commit 阶段在 state 锁内仅做已证明 nothrow 的 move 与标量写。失败时旧 Snapshot 完整保留，不发布不一致复合状态，version 不推进，异常保留并 fail-closed。红测稳定复现、绿测全绿，全量回归通过。

**结论：PASS（P1-1 修复候选完成；不自动宣布 C3-D 封板，须经独立修复验收）。**

SHA256：V1.1 `95EDF48D…7E2AF`；ADR006 `6E16EA…AF2E3`；修复后源码清单 Debug/Release 同源 `ef0787143834bee0f414336d8b1cd7713bd0d6b9a6769c968fc9a21a73932f20`。
