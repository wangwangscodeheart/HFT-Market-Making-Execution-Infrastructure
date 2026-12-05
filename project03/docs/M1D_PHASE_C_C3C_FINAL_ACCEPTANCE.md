# M1D Phase C C3-C Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做只读审查、独立测试重跑和本报告；未修改源码、测试、CMake、历史证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无 tracked diff。
- C3-C2 SHA256 清单 28/28 通过。

## 2. 线程/所有权

- 单 Writer、单 Consumer；`try_take`/`complete` 串行，Worker 每次最多一个 in-flight。
- JournalWriter/JournalFileSink/JournalFile 只由 Worker 访问；Owner 只通过 Admission、snapshot、stop 操作。
- `JournalWorker` 拥有 file/sink/writer/admission/WorkSignal/future；stop 在 join 后关闭文件，之后对象析构。
- 未发现 detach、Worker 使用已销毁文件或 Sink 的路径；Worker 不 join 自身（正常 API 由 Owner 调用），但未加 owner-thread guard（见 P2）。

## 3. 前缀

```text
admitted >= writer_produced >= written >= durable
```

- Admission 成功不发布 written；Worker append 完整后才发布 written；sync 成功才发布 durable。
- 测试验证 written 可在 sync 前观察、durable 仍为 0；sync 后 durable 推进。
- ACK 未在 C3-C 实现；snapshot 仅测试观察，不是 C3-D 正式跨线程发布。
- 无虚假 written/durable；失败路径保持旧 durable。

## 4. Stop/Drain/FinalSync/Close

- `stop` 关闭 Admission/WorkSignal 后 Worker drain 已接受条目；空队列/无 in-flight 后退出。
- FinalSync 在 Worker 线程执行；逐 Batch sync 已使 durable==written，因此通常是 no-op；no-op 仍由 `sync_durable` 检查 Sink ready，测试确认不增加 Flush。
- join 后 Owner 关闭 JournalFile；CloseFailed/CloseUnknown 进入 stop result，不伪装成功；原始 Worker fault 不被 close fault 覆盖，joined 事实保留。
- stop 幂等；重复 stop 不重复 join/close。
- stop_for 超时只返回 timed_out/joined=false/closed=false，不 detach/不 close；后续 stop 可完成。

## 5. Worker 故障与 fail-stop

- write/flush/bad_alloc/hook exception 均 fail-closed；written/durable 不伪报。
- Worker 非预期异常保存 `exception_ptr`，stop 结果可观察；hook exception 测试通过。
- 未观察 fault/exception 的析构 fail-stop：child death test 正常 stop 不 terminate，未观察 write failure 以 42 + sentinel marker 终止。
- 未观察 *exception* 的 death test 未单独覆盖；当前 death test 使用 write failure，析构 fail-stop 路径相同，但 exception_ptr 未观察路径缺少独立 child 证据（P2）。

## 6. 独立测试结果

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
| Debug aggregate | 509 cases / 0 failed / 95,322 assertions |
| Release 全量 CTest | **511/511** |
| Release aggregate | 509 cases / 0 failed / 95,326 assertions |
| MSVC ASan 全量 CTest | **511/511**；exit 0；41.74s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH；TSan 未执行。Debug/Release aggregate 差异来自 latch 分支，测试数量一致。

## 7. 缺陷

### P0

无。

### P1

**P1-1：Worker 外层异常路径不关闭 Admission，可能继续接受无 Worker 处理的任务。**

- 文件：`project03/src/journal_worker.cpp:269-273`。
- 触发：Worker 在 per-item `try` 之外抛异常，例如 `admission_.try_take()`/`wake_.wait()` 的 std::system_error 或状态锁异常。
- 行为：outer catch 只保存 `worker_exception_`、设置 Faulted，未调用 `admission_.close()`/`wake_.close()`。Worker 退出后 Admission 仍可接受新 Batch。
- 影响：`JournalWorker::admit` 可继续成功，admitted produced 推进，但无 Worker 处理；不会产生虚假 written/durable，但违反 fail-closed admission 契约，并可能长期占用队列/in-flight 资源。
- 证据：源码路径静态推导；现有测试覆盖 per-item hook 异常（inner catch 会 close），未注入 outer catch。
- 最小修复：outer catch 设置 fault 后，在状态锁外 `admission_.close(); wake_.close();`；或 `admit` 在 state Faulted 时先拒绝。建议补一个 outer-catch 注入测试。
- 是否阻断 C3-C 验收：**是**。

### P2

1. 未观察 exception 的 death test 未单独覆盖；当前 death test 使用 write failure。
2. `stop_for` 超时后对象仍需后续 stop/join；若 Worker 阻塞在 OS I/O，析构仍可能无界等待。这是已声明限制，不是强制终止。
3. 无 owner-thread guard；如果从 Worker hook 内调用 stop，可能 self-join。正常 Owner 路径不会。
4. `after_take_hook` 是测试 seam，位于生产 config；默认空但需要明确测试专用边界。

### P3

1. TSan 未执行；受控 latch/Worker 并发测试不能替代数据竞争验证。
2. ACK 正式跨线程发布、C3-D/C3-E、Recovery、Dispatch Gate 未实现。

## 8. 最终回答

1. 单 Worker 所有权：**成立**；无正常路径 UAF/detach。
2. 异步写入前缀：**成立**；admitted/writer-produced/written/durable 分离，ACK 未实现。
3. Stop/Drain：**正常路径安全**；P1-1 外层异常路径会破坏 fail-closed admission。
4. FinalSync：**符合**；no-op 受 ready 检查，无额外 Flush。
5. Close/Join：**事实一致**；CloseFailed/Unknown 不伪装成功，fault 不被覆盖。
6. stop_for 超时：**安全（不 detach/close）**；析构阻塞限制已记录。
7. Worker fault 传播：**per-item 路径正确**；outer catch 的 P1-1 需修复。
8. 未观察 fault fail-stop：**真实**（write failure child test）；exception 专项仍缺。
9. P0/P1：**P1-1**。
10. C3-C 正式封板：**暂不建议**，先修复 P1-1。
11. 进入 C3-D：**待 P1-1 修复并复验后再申请**。

**CONDITIONAL PASS**
