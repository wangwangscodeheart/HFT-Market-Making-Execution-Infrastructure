# M1D Phase C C3-C Report: Worker Lifecycle and Fault Closure

日期：2026-12-05（Asia/Tokyo）。本轮完成 C3-C1/C3-C2；未实现 C3-D 跨线程 durable/ACK 发布、C3-E 综合故障验收、Recovery 或 Dispatch Gate。未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1/ADR、CoreLoop、LocalDispatchGate、OMS/Risk/Funds 未修改。
- C3-B 与 C2 已验收成果保留。

## 2. Worker 所有权

`JournalWorker` 拥有：

- JournalFile
- JournalFileSink（借用 JournalFile）
- JournalWriter
- JournalAdmissionQueue
- WorkSignal
- `std::future<void>`
- state mutex/CV 与 stop mutex

Worker 线程是 JournalWriter/JournalFileSink/JournalFile 的唯一访问者；Owner 只调用 `admit`、`snapshot`、`wait_for_processed`、`stop`、`stop_for`。`stop` 在 worker join 后才关闭文件，之后对象析构；不存在 worker 访问已关闭文件或已销毁 Sink 的路径。

## 3. 生命周期状态

内部停止阶段：

```text
Running -> ClosingAdmission -> Draining -> FinalSync -> ClosingFile -> Joined
                                         \-> Failed (fault/close failure)
```

- `stop` / `stop_for` 在 stop mutex 下串行化；admission close 是输入关闭线性化点。
- `stop` 幂等；第二次返回已保存结果，不重复 join/close。
- 正常路径 drain 已 Accepted 任务；队列 close 但已接受条目仍可 `try_take`。
- Worker 空队列且无 in-flight 后执行 FinalSync（逐 Batch sync 已使 durable==written，因此通常为 no-op），再退出。
- Owner join 后调用 JournalFile close；CloseFailed/CloseUnknown 明确进入结果，不伪装成功。
- `stop_for(deadline)` 超时只返回 `timed_out=true/joined=false/closed=false`，不 detach、不释放运行中资源；对象保持可再次 stop。

## 4. Drain 与 Final Sync

- 每个成功 append 后发布 written；只有 sync 成功才发布 durable。
- Worker 每次只持有一个 in-flight；complete 后才取下一个。
- 正常 stop 后 drain 所有已接受 Batch，in-flight token 在完成后释放，queued/in-flight 预算归零。
- FinalSync 在 worker 线程执行；若 durable==written，`sync_durable` 的 no-op 检查 ready 后不额外 Flush；测试用真实 I/O 计数验证 flush 数不增加。
- FinalSync 失败不发布 durable，状态 Faulted；不触发 ACK。

## 5. Stop / Admission 交错

- Admission 先成功 → stop：已接受 Batch drain，无丢失。
- Stop 先 → admission：Stopped，不消耗 boundary，原 Batch 完整返回。
- Latch 受控并发：结果只能是 Accepted 或 Stopped；无重复接收/空洞/死锁。
- 重复 stop 不重复 close/join。
- Close 后 in-flight 仍保留预算，complete 后才释放。

## 6. 故障传播

- write failure / partial write / flush failure / bad_alloc：Faulted，written/durable 不伪报；admission close，未处理队列可审计，不伪报成功。
- Worker 未预期异常：保存原始 `exception_ptr`，Faulted；`stop` 结果带 exception。
- `stop` 结果区分 Worker fault、close result、exception、joined/closed/timed_out。
- 未观察 fault/exception 的析构 fail-stop：child-process death test 验证 normal stop 不 terminate、unobserved failure 以 42 + sentinel marker 终止。
- 不自动 reopen/truncate/repair/retry；不产生 ACK 或发送资格。

## 7. 资源与 Token

- Worker 完成后通过 `admission_.complete` 释放 in-flight token 和预算。
- 失败路径同样 complete 当前 in-flight，避免无法回收的 token；剩余 queued 条目不伪报成功，保留计数/状态供审计。
- 正常 drain 不丢已接受任务；失败路径不无限等待不可处理条目。
- 文件 close 失败/未知保留在 stop result；不重复 close。
- 无 unbounded completion queue。

## 8. 测试结果

| 验证 | 结果 |
|---|---|
| Worker 专项（含 C3 death test） | **15/15** |
| Admission | **16/16** |
| M1C Queue | **7/7** |
| C2-C | **50/50** |
| C1 file-related | **40/40** |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **511/511** |
| Debug aggregate | 509 cases / 0 failed / 95,312 assertions |
| Release 全量 CTest | **511/511** |
| Release aggregate | 509 cases / 0 failed / 95,326 assertions |
| MSVC ASan 全量 CTest | **511/511**；exit 0；41.61s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH；TSan 未执行。

## 9. 风险与未完成

- C3-D 正式跨线程 durable/ACK 发布未实现；当前 snapshot 是测试观察，不是生产 completion 协议。
- C3-E 综合故障/并发验收未执行。
- `stop_for` 超时后对象仍存活；析构仍可能等待阻塞 OS I/O，不能安全 detach。
- `after_take_hook` 是测试 seam，生产默认为空。
- CloseUnknown P2、真实掉电未验证、ACK 不持久化、Recovery/Thread/Queue 之后阶段未实现。
- TSan 未执行；ASan/Release 不替代数据竞争验证。

## 10. Git 与结论

- HEAD 不变；C3-C source/test/CMake 未提交。
- `git diff --check` 干净；受保护架构文件无 diff。
- 报告：`project03/docs/M1D_PHASE_C_C3C_REPORT.md`
- 证据：`project03/evidence-local/2026-12-05-m1d-c3c2/`

**C3-C2 结论：PASS（具备 C3-C 最终独立验收条件）**；不自动进入 C3-D/C3-E。
