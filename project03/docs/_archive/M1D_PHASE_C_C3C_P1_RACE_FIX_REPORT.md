# M1D Phase C C3-C P1-1 Race Closure Report

日期：2026-12-06（Asia/Tokyo）。本轮只修复 Faulted / Admission close 竞态并回归；未进入 C3-D/C3-E，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- `origin/main`：同一 commit
- 工作树：`journal_worker.*`、`journal_worker_tests.cpp`、death probe/test 修改；`.idea/` 未跟踪。
- V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds 未修改。

## 2. 旧竞态

旧顺序：

```text
state = Faulted -> unlock -> admission_.close()
```

`JournalWorker::admit` 直接调用 `admission_.admit`，不检查 Worker 状态。可达：

```text
Worker: Faulted visible, admission still accepting
Owner: admit accepted, boundary/produced advances
Worker: admission close, exits, no consumer
```

受影响：append failure、sync failure、per-item catch、outer catch，以及 complete-token failure。

## 3. 确定性红测试

新增测试 seam：

- `fault_hook`（`std::function<void(JournalWorker&)>`，生产默认空）。
- `fail_closed` 在 Faulted 发布后调用 hook；hook 在资源清理窗口内调用 `JournalWorker::admit`。

红测试：

```text
JOURNAL_WORKER_fault_hook_admission_window_is_closed
```

旧代码结果：`FAIL ... probe->result.error==Stopped || Poisoned`，共 5 assertions；证明 Faulted 后仍可成功 Admission。

证据：`project03/evidence-local/2026-12-06-m1d-c3c-p1-race-red-02/`

## 4. 修复

新增私有 `JournalWorker::fail_closed`：

1. 先保存原始 `exception_ptr`（不覆盖已有异常）；
2. `admission_.close()`；
3. `wake_.close()` 局部 try/catch；
4. 状态锁内置 Faulted；
5. 调用测试 `fault_hook`。

所有 fault 出口统一使用：

- append 返回失败；
- sync 返回失败；
- per-item catch；
- outer catch；
- complete token 失败；
- final sync 失败。

结果：Faulted 发布前 Admission 已关闭；Faulted 对外可见后不可能再成功 Admission。关闭前已线性化的 Admission 属于 fault 前已接受任务，保留其已接受事实，但不会被伪报为 written/durable。

## 5. 锁顺序与异常安全

- `fail_closed` 不在持有 state mutex 时调用 admission close。
- `admit` 只使用 admission mutex。
- `snapshot` 使用 state→admission；worker 的 `complete_item` 先释放 admission 再取 state，无反向持锁。
- `stop`/`stop_for` 的 `begin_stop` 先 close admission，再等待 worker；fault 与 stop 都幂等。
- 原始 exception_ptr 在 close 前保存；wake close 异常被捕获，不覆盖原始 fault。
- admission close 为已批准的 noexcept 接口；close 失败不会发布虚假安全状态。
- 未发现死锁、join-self（正常 Owner 路径）或 UAF。

## 6. 绿灯与回归

- 红测试修复后 **13 assertions PASS**。
- `JOURNAL_WORKER_outer_loop_exception_closes_admission` 保持 PASS。
- 失败测试改为先 `stop()` join，再读取 stop snapshot，避免 Faulted 发布后 in-flight 尚未 complete 的测试侧竞态；不改变生产契约。
- Death test 覆盖正常 stop、未观察 write failure、未观察 outer exception；三者均为 42 + sentinel marker（异常场景）。

## 7. 测试结果

| 验证 | 结果 |
|---|---|
| Worker 专项（含 death test） | **17/17** |
| Admission | **16/16** |
| M1C Queue | **7/7** |
| C2-C | **50/50** |
| C1 file-related | **40/40** |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **513/513** |
| Debug aggregate | 511 cases / 0 failed / 95,343 assertions |
| Release 全量 CTest | **513/513** |
| Release aggregate | 511 cases / 0 failed / 95,349 assertions |
| MSVC ASan 全量 CTest | **513/513**；exit 0；40.29s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH；TSan 未执行。

## 8. 资源与故障

- Faulted 前已 Accepted 的 Batch 保留 accepted 事实；Faulted 后不再接受新任务。
- 失败路径仍 complete 当前 in-flight token；queued 残留保留供审计。
- 不发布虚假 written/durable；已有 durable 不回退。
- 不自动 ACK、reopen、truncate、repair 或重试。
- CloseFailed/CloseUnknown 仍由 stop result 明确报告，原始 worker fault 不被覆盖。

## 9. 剩余风险

### P0/P1

无。

### P2

1. `stop_for` 超时后析构仍可能等待阻塞 OS I/O；没有强制取消。
2. 无 owner-thread/self-join guard；正常 Owner 路径不会触发。
3. `before_take_hook` / `after_take_hook` / `fault_hook` 为测试 seam，默认空但位于生产 config。
4. TSan 未执行；受控 latch/death test 不替代数据竞争验证。

### P3

- C3-D 正式跨线程 durable/ACK、C3-E、Recovery、Dispatch Gate 未实现。

## 10. 结论

- P1-1 Faulted→Admission close 竞态已关闭。
- Faulted 对外可见后不可能成功 Admission。
- 原始 exception_ptr、fail-stop、stop/join、durable 前缀均保持正确。
- Debug/Release/ASan 513/513 通过。

**PASS**：具备第三次独立验收条件；不自动封板 C3-C，不进入 C3-D/C3-E。