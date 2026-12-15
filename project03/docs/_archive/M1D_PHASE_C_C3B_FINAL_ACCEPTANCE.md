# M1D Phase C C3-B Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做只读审查、独立测试重跑和本报告；未修改源码、测试、CMake、历史证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无 tracked diff。
- C3-B B2 SHA256 清单 25/25 通过。

## 2. Admission 原子性与所有权

**结论：成立。**

`journal_admission.cpp:58-173`：

1. admission mutex 内检查 Poisoned/Counter/Closed。
2. 校验 writer identity、`validate_journal_batch`、`journal_batch_boundary`、`batch==next_batch`、`previous_last==produced`。
3. 计算 wire/memory 并检查 pending/queue/双预算。
4. 预留 produced/next、queued 与预算，再调用 `BoundedQueue::try_push`。
5. push 成功是唯一线性化点；条目已入队，boundary 已发布。
6. push 失败/Closed：回滚 produced/next/queued/预算，原 Batch 完整返回。
7. push 异常：catch 回滚并 Poison；`BoundedQueue` 的 `JournalQueuedBatch` move 为 noexcept，`try_push` 在 Full/Closed 时在移动前返回。

不存在“成功入队但报告失败”或“报告成功但未入队”的路径；拒绝路径不消费 boundary。

## 3. 连续 Boundary 与重试

- QueueFull/CapacityExceeded/Stopped：produced/next_batch 不变，`boundary_consumed=false`，Batch 完整保存在 result.rejected。
- QueueFull 后出队并重试同一 Batch 成功，BatchNo/sequence 无空洞、无重复任务。
- `previous_last` 必须等于当前 produced；Wrong writer/sequence gap Poisoned，不发布 boundary。
- BatchNo/sequence 最大值接受最后一项后设置 counter_exhausted、next_batch=0；后续 CounterExhausted，不回绕。

## 4. Completion Token

- 每条 admitted Batch 分配 `JournalQueuedBatch::token`；`try_take` 将 token 与 wire/memory 登记到 in-flight 表。
- `complete` 只按 token 查找并释放登记的 wire/memory，不信任调用方伪造尺寸。
- double complete / forged token 返回 false，不释放其他任务预算，并 fail-closed Poisoned。
- 多 in-flight 可乱序 complete，预算正确归零。
- Token 是单 Admission 实例内的可信 Worker 生命周期标识，不是安全认证凭证；跨实例混用/恶意猜测不在信任边界内。若未来允许不可信调用方，应增加实例身份或认证，不属于 C3-B。

## 5. 资源预算

- 固定 queue capacity、wire/memory 双预算；`max_pending_batches = capacity + 1`。
- wire 按 Header+Records+Trailer checked 计算；memory 计入 `JournalBatch`、records vector capacity、payload capacity，不忽略 vector slack。
- queued + in-flight 同时计费；`try_take` 只分类，不释放总预算；`complete` 才释放对应 token 的预算。
- close 后 in-flight 仍计费；非法 complete 不改变预算；无无界备用队列。
- 当前 API 允许取出多个 in-flight；总资源仍受 max pending/预算约束。C3-C 若采用单 Worker 单 in-flight，必须在该层明确并保持该契约。
- `in_flight_` 固定 reserve 到 max pending；queue slots/对象开销为固定有界项。Writer encode buffer 属于 C3-C 的额外上界，B1/B2 未宣称整体异步 Journal 内存上界已完成。

## 6. Close / Admission 交错

- Admission 先成功 → close：已接受条目保留可 drain；新 admission Stopped。
- Close 先 → admission：Stopped，produced/next 不变，原 Batch 完整。
- Latch 并发 close/admit（8 次）结果只能 Accepted 或 Stopped；无 boundary/queue 不一致、无死锁。
- 重复 close 幂等；close 后 in-flight 预算保持到 complete。
- 锁顺序：admission mutex → BoundedQueue mutex（admit/try_take/close/snapshot）；没有 BoundedQueue → admission 的反向持锁路径。

## 7. Poisoned 与 C2 边界

- Invalid identity/sequence/format 是核心协议故障，fail-closed Poisoned；QueueFull/Capacity/Stopped 绝不 Poison。
- Poisoned 关闭新 admission，但已接受队列/in-flight 仍可追踪、drain/complete。
- C3-B 不写 Journal、不 Flush、不 ACK、不修改 C2 Writer；produced 仅为未来异步通道 admission 前缀，不等于 written/durable。
- 尚未启动 Writer 线程、durable completion 或发送资格。

## 8. 独立测试结果

| 验证 | 结果 |
|---|---|
| Admission 专项 | **16/16** |
| M1C Queue | **7/7** |
| C2-C 回归 | **50/50** |
| C1 file-related | **40/40** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **496/496** |
| Debug aggregate | 495 cases / 0 failed / 95,157 assertions |
| Release 全量 CTest | **496/496** |
| Release aggregate | 495 cases / 0 failed / 95,159 assertions |
| MSVC ASan 全量 CTest | **496/496**；exit 0；38.54s；stderr 0 字节；无 ASan marker |

Debug/Release assertion 数差异来自 latch 交错测试 Accepted/Stopped 分支不同，测试数量一致。ASan 使用当前进程临时 PATH；TSan 未执行。

## 9. 风险分级

### P0

无。

### P1

无。

### P2

1. Completion token 不是跨实例唯一或安全认证凭证；可信 Worker 必须不得把旧 token 用于新 Admission 实例。当前契约是防编程错误，不是抗恶意伪造。
2. 当前 API 允许调用方取出多个 in-flight；总资源有界，但 C3-C 采用单 Worker 时必须明确单 in-flight 消费契约。
3. 非法 identity/sequence 可由调用方触发 Poisoned；这是 C3-A 批准的 fail-closed 协议边界，前提是 admit 只接受可信 Core 组成的 Batch。

### P3

1. `try_push` 异常、AllocationFailure、预算算术溢出没有独立可注入测试；标准路径无分配、move 为 noexcept，源码有 checked 回滚，未引入人为异常入口。
2. QueueFull 与 close 相邻未单独成例，但二者各自的 close/QueueFull 测试和 admission-close latch 已覆盖。
3. TSan 未执行；admission/close 的受控交错已测，完整 Worker 并发留待 C3-C。
4. C3-B 不实现 Writer Thread、durable/ACK 桥接、stop/drain/join，不构成整体异步 Journal 完成。

## 10. 最终回答

1. Admission 是否具备明确线性化点：**是**；成功 push 是唯一发布点。
2. QueueFull/Stopped 是否不消耗 Boundary：**是**。
3. 被拒绝 Batch 是否完整保留：**是**；result.rejected 持有完整 Batch。
4. Completion Token 是否防重复释放和错误释放：**是（实例内、可信调用方）**；跨实例/恶意不属于契约。
5. queued/in-flight 预算是否严格有界：**是**；max pending + wire/memory 双预算。
6. Close/Admission 交错是否安全：**是**。
7. Poisoned 是否符合批准契约：**是**；协议违例 fail-closed，普通拒绝不 Poison。
8. 与 C2 顺序 Writer 的边界是否正确：**是**；Admission 不触及文件/Written/Durable/ACK。
9. 是否存在 P0/P1：**无**。
10. 是否建议正式封板 C3-B：**建议**。
11. 是否建议批准 C3-C：**建议申请 C3-C 授权**；本轮不自动进入 C3-C。

**PASS**
