# M1D-R2-B2A 前置审查：C3 Worker Fault / in-flight Token 竞态定位

日期：2026-12-07。本轮仅只读源码审查、确定性复现、契约判断与建议；未修改生产源码、测试、CMake，未 commit/push/reset/clean，未进入 R2-B3/B4。本文结论取代 R2-B2A 报告中对该现象的首版 P1 描述。

## 1. 实际 Git 状态

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；分支 `main`；HEAD = `104fb5e6c00234ef8901235a72896035804a2c77`。
- 已跟踪修改仅 `project03/CMakeLists.txt`（R2-B2A 接线，3+/3−）。
- 未跟踪：`journal_coordinator.hpp/.cpp`、`journal_coordinator_tests.cpp`、`test_header_compile.cpp`、R2-B2A 报告、`.idea/`。
- 已封板 C1/C2/C3 源码与测试无修改；本轮未新增任何源码/测试/CMake 改动，仅新增本报告与 `evidence-local/2026-12-07-m1d-r2b2a-c3-race/` 证据。

## 2. 真实失败断言

测试：`project03/tests/journal_worker_tests.cpp:1320 JOURNAL_WORKER_e2_fault_with_queued_residue_stop_bounded`（文件未修改）。

确定性窗口下第一个被违反的断言是：

```text
1346: CHECK_EQ(faulted.admission.in_flight_batches,std::size_t{0});
```

在故障发布瞬间，真实快照为 `Faulted + in_flight_batches==1`，该断言必失败。次生失败模式：若 Owner 的 5s `wait_for_processed` 先超时、故障尚未发布，则 `1336 CHECK_EQ(faulted.state, Faulted)` 先失败。任一断言抛出后，`JournalWorker` 析构发现“未观测的失败 stop”并调用 `std::terminate`，因此测试进程无 PASS/FAIL 输出，直接 exit 3（Debug）或 `0xc0000409`（ASan fail-fast）。

压力证据：本轮复核 30 次失败 6 次；前一轮 100 次失败 10 次；CTest `--repeat until-fail:20` 第 15 次失败（3.17s，无输出）；ASan 全量曾 1 次 `0xc0000409`。日志：`evidence-local/2026-12-07-m1d-r2b2a/c3-worker-flake-{stress,ctest-repeat}.log`。

## 3. 完整竞争时序（确定性复现）

使用现有 seam：`before_take_hook` 冻结 Worker 取数 + `fault_hook` 冻结“Faulted 已发布、complete 未执行”窗口；FakeIo 在第 2 个 batch 写入失败。探针与 3 次一致输出：`evidence-local/2026-12-07-m1d-r2b2a-c3-race/deterministic-probe.{cpp,log}`（仓库外临时编译，链接现有 `p03_persistence_test.lib`）。

| 时刻 | state | written/durable/admitted | queued (wire) | in-flight (wire) | admission |
|---|---|---|---|---|---|
| 故障前（3 批已 admit，Worker 被 Gate 冻结） | Running | 0/0/3 | 3 (924B) | 0 | accepting=1, closed=0 |
| **Faulted 已发布，fault_hook 阻塞，complete 未执行** | **Faulted** | **1/1/3** | **1 (308B)** | **1 (308B)** | accepting=0, closed=1 |
| fault_hook 释放，`complete_item()` 执行后 | Faulted | 1/1/3 | 1 (308B) | 0 (0B) | closed=1 |
| `stop()` join + close 后 | Faulted | 1/1/3 | 1 (308B) | 0 (0B) | closed=1, close_calls=1 |
| 第二次 `stop()` | 不变 | 不变 | 不变 | 不变 | close_calls 仍为 1 |

- 预算：故障窗口 queued+in-flight = 616B ≤ 1 MiB；complete 后 308B；无突破。
- 前缀：written=1、durable=1；admitted=3 是“已接受但未写”的后缀，不是 durable 前缀空洞；无虚假 durable/ACK。
- 资源：in-flight 1→0 恰好一次；close 恰好一次；重复 stop 幂等；无 double complete、无预算负值、无 UAF。
- `stop()` 结果：`ok=false（Faulted）、joined=true、closed=true、timed_out=false`；故障后 Worker 线程已退出，队列残留按契约保留。

## 4. 已批准的生命周期契约（源码 + 正式设计）

1. **Faulted 何时发布**：`fail_closed` 先 `admission_.close()`、`wake_.close()`，再在 `state_mutex_` 内置 Faulted 并 notify，最后调用 `fault_hook`（`journal_worker.cpp:109-121`）。
2. **Admission 何时关闭**：Faulted 发布之前（`:114`），close-first。
3. **in-flight token 何时释放**：故障路径在 `fail_closed` 返回后由 `complete_item()` 执行 `admission_.complete`（`:231-239`、`:243-247`）。
4. **queued residue**：允许保留。C3-E 契约明确“fault 后队列残留 queued/in-flight 可审计、有界、无虚假 written/durable”；本测试自身在 fault+stop 后也断言 queued=1（`journal_worker_tests.cpp:1361`）。
5. **Faulted 是否承诺全部结算**：否。只承诺 close-first、durable/ACK 不回退、不自动 ACK/恢复。
6. **Joined/Stopped**：`stop` 先 join；`joined` 表示 Worker future 已结束。正常 drain 才进入 Stopped；Faulted 后 stop 仍可 joined/closed，但 `ok=false`。
7. **Snapshot 能否看到 Faulted + in-flight=1**：能。`snapshot()` 在状态锁内复制 state，再取 admission 诊断快照；两者不是同一线性化点。C3-D 契约明确“QueueSnapshot/预算不保证与核心前缀同一原子时间点”。
8. **是否合法过渡态**：是。Faulted 发布与 complete 释放是两个独立线性化点；契约未把二者合并。
9. **Stop/Join 后**：in-flight=0、文件关闭一次、无 double complete；queued residue 仍保留（待崩溃丢弃/审计），符合 C3-E。
10. **序号/预算/异常**：durable 前缀无空洞、无虚假 durable；预算不突破；token 唯一且 `completed` guard 防重复；异常在 `fail_closed` 前保存到 `worker_exception_`，不丢失。

## 5. 是否存在真实生产错误

**否。** 生产契约只要求：
`Faulted 发布前 close admission`，以及 `Stop/Join 后 in-flight 结算`；
并未要求“Faulted 可见时 in-flight 已为 0”。确定性复现证明该组合是合法过渡态，且最终资源/前缀/关闭行为正确。

唯一可改进项是**文档精确性**：建议在 C3-D/C3-E 文档补一句“Faulted 发布与 in-flight 释放为两个线性化点；Faulted 后、complete 前 snapshot 可合法观察到 in_flight=1；只有 stop/join 后的最终快照要求 in_flight=0，queued residue 保留”。这不是生产缺陷。

## 6. 风险分级

- **A（主）：测试同步假设错误，生产契约未违反。** 测试把“Faulted 可见”错误等同于“全部资源已结算”，并在断言失败后触发未观测 stop 的 fail-stop。
- **B（仅文档澄清）：生命周期契约表述可更明确**，建议补充上述线性化点说明；无生产代码变更需求。
- **C：不存在。** 未发现 P0/P1/P2 生产缺陷；该问题只影响回归门禁的稳定性（测试级 P1），不影响 C3 生产语义。

## 7. 对 R2-B2A 的影响

**不影响。** Coordinator 不读取也不断言 in-flight：

- `wait_durable` 只检查 state 与 last_durable 覆盖；观察到 Faulted/Stopped 即 fail-closed，不做 step。
- ACK 与 fault 竞争：ACK 仅在 state 锁内确认已发布 durable；ACK 成功后 Coordinator 再次执行 `post_ack_precheck`，若已 Faulted 则拒绝 step。
- 若故障恰好发生在 post-ACK 检查之后、step 之前，该输入已经 durable+ACK，step 仍满足 Write-Ahead 契约；随后 Decision 写入失败会 fail-closed，绝不重试 step。
- 等待/Stop/Join：Coordinator 析构与 `shutdown` 都显式 `stop()`，不会走测试的“未观测 stop → terminate”路径；无额外死锁。
- 不越过已发布 durable、不重复 step、不自动发送/开 Gate。

## 8. 最小修复建议（等待授权，未实施）

仅改测试，不改生产：

1. **首选**：`wait_for_processed` 返回后，先有界等待 `in_flight_batches==0`（如 5s 内 1ms 轮询），再断言其余字段；或先 `stop()`，用 `stopped.snapshot` 断言结算后的预算与 close 次数。
2. **更强的契约测试**：用 `fault_hook` 冻结“Faulted 已发布、complete 未执行”，显式断言合法过渡态 `Faulted + closed + in_flight==1 + queued==1`；释放后再断言 `in_flight==0`，最后 stop 断言 residue/close。
3. 不要放宽 `in_flight==0` 的最终断言，也不要把 Faulted 与资源结算合并成同一时点。
4. 文档补线性化点说明（见 §5）。

## 9. 是否可继续 R2-B2A 独立验收

**可以。** 本轮未发现 C3 生产错误，也未发现该竞态影响 Coordinator 的 Write-Ahead、ACK、Step 或 Stop 收敛。R2-B2A 的 37/37 专项与 Debug/Release/ASan 全量绿色证据仍然有效。

但全量回归门禁在该测试修复前存在偶发非 0 退出（测试级 P1）。建议：独立验收可基于 R2-B2A 专项 + 已记录的绿色全量重跑继续；若要稳定全量门禁，应由 C3 所有者按 §8 单独授权修复测试/补契约说明，而不是把它归因于 B2A 或修改生产语义。
