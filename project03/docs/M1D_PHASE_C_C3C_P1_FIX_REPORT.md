# M1D Phase C C3-C P1-1 Fix Report

日期：2026-12-06（Asia/Tokyo）。本轮只修复 P1-1 并做回归；未进入 C3-D/C3-E，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- `origin/main`：同一 commit
- 工作树：本站修改 `journal_worker.*`、`journal_worker_tests.cpp`、death probe/test；`.idea/` 未跟踪。
- V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds 未修改。

## 2. P1-1 根因

修复前 `journal_worker.cpp:269-273` 外层 catch：

- 保存 `worker_exception_`；
- 设置 Faulted；
- **未** `admission_.close()` / `wake_.close()`。

若异常发生在 per-item try 之外（`try_take`、`wake_.wait` 等），Worker 退出后 Admission 仍 accepting。Owner 可继续成功 `admit`，但无 Worker 消费。没有虚假 written/durable，但违反 fail-closed admission 契约。

## 3. 先红后绿

新增确定性 seam：

- `JournalWorkerConfig::before_take_hook`（生产默认空）；
- Worker 在 `try_take` 前调用；异常落入外层 catch。

红测试：

```text
JOURNAL_WORKER_outer_loop_exception_closes_admission
```

修复前结果：exit=3，测试进程因未观察 Faulted 析构 fail-stop 终止；证明 Admission 仍接受 Batch，后续测试路径无法正常完成。

证据：`project03/evidence-local/2026-12-06-m1d-c3c-p1-red-04/`

修复后结果：**16 assertions PASS**，exit=0。

证据：`project03/evidence-local/2026-12-06-m1d-c3c-p1-green-02/`

## 4. 最小修复

`journal_worker.cpp:271-279` 外层 catch 现在：

1. 保存原始 `std::current_exception()`；
2. 设置 Faulted / fault；
3. 在状态锁外 `admission_.close()`；
4. `wake_.close()` 使用局部 try/catch，保留原始异常，不让清理异常覆盖原始 fault。

原始 exception_ptr 不被清理异常覆盖；Worker 已 Faulted；新 Admission 被关闭。

## 5. 修复后行为

- 外层异常后 `admit` 返回 Stopped（Admission closed），`accepted=false`、`boundary_consumed=false`。
- 被拒绝 Batch 完整返回，不消耗 BatchNo/sequence。
- produced/written/durable 不推进。
- Worker stop 仍可 join、close，并观察原始 exception_ptr。
- 已有 durable prefix 不回退；不自动 ACK、不 reopen/repair/retry。
- 未观察外层异常析构仍由既有 fail-stop 契约终止。

## 6. Death test

`journal_worker_death_probe` 新增 `unobserved_outer_exception` 模式：

- 正常 stop：exit 0，无 marker；
- 未观察 write failure：42 + marker；
- 未观察外层 exception：42 + marker。

`JOURNAL_WORKER_unobserved_failure_fail_stop` 通过；child process 不阻塞主测试。

## 7. 测试结果

| 验证 | 结果 |
|---|---|
| Worker 专项（含 death test） | **16/16** |
| Admission | **16/16** |
| M1C Queue | **7/7** |
| C2-C | **50/50** |
| C1 file-related | **40/40** |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **512/512** |
| Debug aggregate | 510 cases / 0 failed / 95,338 assertions |
| Release 全量 CTest | **512/512** |
| Release aggregate | 510 cases / 0 failed / 95,342 assertions |
| MSVC ASan 全量 CTest | **512/512**；exit 0；38.99s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH；TSan 未执行。

## 8. 剩余风险

### P0/P1

无。

### P2

1. `stop_for` 超时后析构仍可能等待阻塞 OS I/O；没有强制取消。
2. 无 owner-thread guard；从 Worker 测试 seam 内调用 stop 可能导致 self-join（非正常 Owner 路径）。
3. `before_take_hook` / `after_take_hook` 是测试 seam，默认空但位于生产 config；需保持测试专用边界。

### P3

1. TSan 未执行；受控 latch/death test 不替代数据竞争证明。
2. C3-D 正式跨线程 durable/ACK 发布、C3-E 综合验收、Recovery、Dispatch Gate 未实现。

## 9. 结论

- P1-1 已修复并有先红后绿证据。
- 外层异常 fail-closed、原始 exception_ptr 保留、无虚假 written/durable。
- Debug/Release/ASan 512/512 通过。
- 具备 C3-C 二次独立验收条件。

**PASS**（具备二次独立验收条件）；不自动封板 C3-C，不进入 C3-D/C3-E。