# M1D Phase C C3-C P1-1 Reacceptance

日期：2026-12-06（Asia/Tokyo）。本轮只做二次独立审查与重跑；未修改源码、测试、CMake、历史证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- `origin/main`：同一 commit
- 工作树：P1 修复尚未提交；`.idea/` 未跟踪。
- V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds 无 diff。
- P1 修复证据清单 29/29 通过。

## 2. P1-1 修复复核

外层 catch 现在：

1. 保存原始 `std::current_exception()`；
2. 设置 Faulted / fault；
3. 状态锁外 `admission_.close()`；
4. `wake_.close()` 单独 try/catch，避免次生异常覆盖原始 exception_ptr。

新测试 `JOURNAL_WORKER_outer_loop_exception_closes_admission` 绿灯 16 assertions；outer-exception death test 通过。原始 exception_ptr、Faulted、fail-stop、拒绝 Batch 完整返回均成立。

## 3. P1 竞态：仍然存在

**结论：P1-1 未完全关闭。**

外层 catch 的真实顺序仍是：

```text
state_ = Faulted
unlock(state_mutex_)
admission_.close()
```

`JournalWorker::admit`（`journal_worker.cpp:58-61`）直接调用 `admission_.admit`，**不检查 Worker 的 Faulted 状态**。因此存在以下可达交错：

```text
Worker: set state Faulted, unlock
Owner: admission_.admit(...)  // Admission still accepting
Owner: accepted, produced/boundary advances
Worker: admission_.close()
Worker: exits (no consumer)
```

同一顺序也存在于其它 fault 路径：

- append failure：`journal_worker.cpp:197-199`（先 set_fault，再 admission_.close）
- sync failure：`journal_worker.cpp:215-217`
- per-item inner catch：`journal_worker.cpp:242-244`
- outer catch：`journal_worker.cpp:275-277`

影响：Faulted 已发布后，Owner 仍可能成功 Admission；该 Batch 无 Worker 消费；produced/boundary 推进但无 written/durable。没有虚假 durable，但违反 fail-closed Admission 契约，并可能留下无人处理的预算/队列项。

现有绿灯测试先等待 Faulted，再调用 admit；此时 admission_.close() 通常已完成，因此没有覆盖该并发窗口。它不是对竞态的确定性证明。

## 4. 最小修复建议（本轮未实施）

任选其一，优先最小：

1. 引入私有 `fail_closed(fault, exception)`：
   - 先保存 exception_ptr；
   - **先** `admission_.close()`；
   - 再 `wake_.close()`（保护）；
   - 最后 set Faulted/fault。
   这样 Faulted 发布后不可能再有成功 Admission；并发于 close 前的 Admission 线性化在 fault 发布之前，按任务书作为“已接受但未完成”处理。
2. 或在 `JournalWorker::admit` 与 fault 路径共享同一状态锁：持锁检查 Running 并在锁内完成 admission push；Faulted 发布与 Admission 互斥。需保持 state→admission 锁顺序，避免与 queue 内部锁反转。

建议补一个确定性 latch 测试：暂停在 Faulted 发布与 admission.close 之间，证明当前窗口；修复后断言该窗口不可达。

## 5. 其余 P1 修复项

- 原始 exception_ptr：**保留**。
- Faulted：**准确发布**。
- 未观察失败 fail-stop：**可信**；write failure 与 outer exception 子进程均 42 + sentinel。
- Stop/Join：可回收；close/join 事实未被覆盖。
- 无虚假 durable：成立。
- 无 P0。

## 6. 独立测试结果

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
| Debug aggregate | 510 cases / 0 failed / 95,334 assertions |
| Release 全量 CTest | **512/512** |
| Release aggregate | 510 cases / 0 failed / 95,342 assertions |
| MSVC ASan 全量 CTest | **512/512**；exit 0；43.77s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH；TSan 未执行。

## 7. 风险

### P0

无。

### P1

**P1-1（未完全修复）**：Faulted 发布与 admission_.close 之间存在成功 Admission 窗口；源码位置 `journal_worker.cpp:197-199`、`:215-217`、`:242-244`、`:275-277`，Owner 入口 `:58-61`。

### P2

1. `stop_for` 超时后析构仍可能等待阻塞 OS I/O。
2. 无 owner-thread/self-join guard。
3. `before_take_hook`/`after_take_hook` 测试 seam 位于生产 config。
4. 未观察 outer exception death test 已补齐；write failure 与 exception 路径均覆盖。

### P3

1. TSan 未执行。
2. C3-D 正式跨线程 durable/ACK 发布、C3-E、Recovery、Dispatch Gate 未实现。

## 8. 最终回答

1. P1-1 是否真正修复：**否**；只修复了“Faulted 后最终会 close”，未关闭 Faulted→close 的竞态窗口。
2. Faulted 与 Admission close 是否存在竞态窗口：**是**，源码与交错可达。
3. 外层异常是否保留原始 exception_ptr：**是**。
4. 未观察异常 fail-stop 是否可信：**是**。
5. Stop/Fault 交错是否安全：**无死锁/无虚假 durable，但 Admission 窗口仍违反 fail-closed**。
6. 是否仍有 P0/P1：**P1-1 仍在**。
7. 是否建议 C3-C 正式封板：**否**。
8. 是否建议批准 C3-D：**否**，先关闭 P1-1 并加确定性竞态测试。

**CONDITIONAL PASS**