# M1D Phase C C3-C Third Independent Acceptance

日期：2026-12-06（Asia/Tokyo）。本轮只做只读审查、独立测试重跑和本报告；未修改源码、测试、CMake、历史证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- `origin/main`：同一 commit
- 工作树：P1 竞态修复未提交；`.idea/` 未跟踪。
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds 无 tracked diff。
- P1 race evidence manifest 29/29 通过。

## 2. P1-1 线性化证明

`journal_worker.cpp:76-87` 的 `fail_closed` 现在：

1. 先保存原始 exception_ptr（若存在）；
2. `admission_.close()`；
3. `wake_.close()` 局部保护；
4. 再在 state mutex 内置 Faulted；
5. 最后调用测试 `fault_hook`。

`admission_.close()` 在 `admission_.admit()` 的同一 admission mutex 下线性化（`journal_admission.cpp` 的 close/admit）。因此：

- close 返回后，`admit` 必定看到 closed，返回 Stopped，不再入队。
- Faulted 在 close 之后发布，所以 Faulted 对外可见后不可能再有成功 Admission。
- close 之前成功线性化的 Admission 属于 fault 前已接受任务，保留 accepted 事实；不会被改写成 written/durable。
- 没有其他公开路径绕过 `JournalWorker::admit`；`admission_` 不可从外部直接访问。
- `JournalAdmissionQueue` 没有 reopen；close 后 `try_push` 返回 Closed。

## 3. 六类 fault 出口

全部使用统一 `fail_closed`：

1. append failure：`journal_worker.cpp:208`
2. sync failure：`:221`
3. per-item catch：`:241`
4. outer catch：`:267`
5. completion token failure：`:232`
6. final sync failure：`:258`

`stop`/`stop_for` 的 `worker_.get` 异常路径在 `begin_stop` 已关闭 Admission 后设置 fault（`:147`、`:171`）；不存在先发布 Faulted 再关闭 Admission 的路径。

Faulted 后不发布 written/durable；原始 exception_ptr 不被 wake close 异常覆盖；不自动 ACK/reopen/repair/retry。

## 4. 红绿测试

`JOURNAL_WORKER_fault_hook_admission_window_is_closed`：

- 旧实现：Faulted 发布后、close 前，hook 内 `admit` 成功；测试在边界断言失败（5 assertions），证据 `2026-12-06-m1d-c3c-p1-race-red-02`。
- 新实现：close 后 hook 内 `admit` 返回 Stopped，boundary 不消耗，Batch 完整返回；13 assertions PASS。
- 测试 hook 是确定性 seam，不使用 sleep；失败测试改为先 `stop`/join 再读取 stop snapshot，消除测试侧“Faulted 已发布但 in-flight 尚未 complete”的竞态。
- Death test 覆盖正常 stop、未观察 write failure、未观察 outer exception；42 + sentinel marker。

## 5. Lock order

- `fail_closed` 不持 state lock 调 admission close；close 后再取 state。
- `admit` 仅使用 admission mutex。
- `snapshot` state→admission；worker `complete_item` 先释放 admission 再取 state，无反向持锁。
- `stop`/`stop_for` 的 `begin_stop` 先关闭 Admission，再等待 Worker；fault/stop 并发均幂等。
- 未发现 ABBA、死锁、join-self（正常 Owner 路径）或 UAF。
- admission close 是 noexcept 接口；wake close 异常被局部捕获，不覆盖原始故障。

## 6. 独立测试结果

| 验证 | 结果 |
|---|---|
| P1 race 专项 / Worker | **17/17** |
| Admission | **16/16** |
| M1C Queue | **7/7** |
| C2-C | **50/50** |
| C1 file-related | **40/40** |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **513/513** |
| Debug aggregate | 511 cases / 0 failed / 95,335 assertions |
| Release 全量 CTest | **513/513** |
| Release aggregate | 511 cases / 0 failed / 95,349 assertions |
| MSVC ASan 全量 CTest | **513/513**；exit 0；39.52s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH；TSan 未执行。测试退出码来自 ctest/直接进程 `$LASTEXITCODE`，未使用空值或过期 `Start-Process.ExitCode` 作为成功依据。

## 7. 资源与故障事实

- Faulted 前已 Accepted 任务保留 accepted 事实；Faulted 后新任务拒绝。
- 失败路径 complete 当前 in-flight token；queued 残留保留可审计。
- token release 不等同 durable/success；无虚假 written/durable；已有 durable 不回退。
- 未观察到 double complete 或无限资源泄漏。
- stop/join 不抹除原始 fault/exception。

## 8. 遗留风险

### P0/P1

无。

### P2

1. `stop_for` 超时后析构仍可能等待阻塞 OS I/O；没有强制取消。
2. 无 owner-thread/self-join guard；正常 Owner 路径不会触发。
3. `before_take_hook` / `after_take_hook` / `fault_hook` 为测试 seam，默认空但位于生产 config。
4. TSan 未执行；受控 latch/death test 不替代数据竞争验证。

### P3

- C3-D 正式跨线程 durable/ACK 发布、C3-E、Recovery、Dispatch Gate 未实现。

## 9. 最终回答

1. P1-1 是否从所有 fault 出口完全消除：**是**；六类出口统一 close-first。
2. Faulted/Admission close 是否具有正确线性化关系：**是**；Faulted 发布前 admission 已关闭。
3. 确定性红绿证据是否可信：**是**；旧实现 Accepted，新实现 Stopped。
4. 锁顺序是否安全：**是**；无反向持锁/ABBA。
5. 原始 exception_ptr 是否保留：**是**；close 前保存，清理异常不覆盖。
6. Stop/Fault 交错是否安全：**是**；无死锁/重复 join/close。
7. 资源和 durable 前缀是否正确：**是**；无虚假 durable，token 与队列可审计。
8. 是否仍有 P0/P1：**无**。
9. C3-C 是否可以正式封板：**可以**。
10. 是否建议进入 C3-D：**建议申请 C3-D 授权**；本轮不自动进入。

**PASS**