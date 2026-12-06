# M1D Phase C C3-E4 Report: Resource Bounds, Sustained Run, Final Acceptance Prep

日期：2026-12-06（Asia/Tokyo）。本轮以测试与只读审查为主：新增 5 个 E4 专项；未改生产源码/持久化语义/C2/C3-D/Admission/Core/OMS/Risk/Funds/V1.1/ADR；未 commit/push/reset/clean，未进入后续阶段。

## 1. 基线 / 工作区

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 本轮仅改 `tests/journal_worker_tests.cpp`（+5 E4 用例与 BurstGate 辅助）。`journal_worker.hpp/.cpp`、death probe/test、CMake 的差异为 C3-D P1-1 / C3-C / C3-E3 历史成果，本轮未改。
- protected source/ADR tracked diff 为空；V1.1 `95EDF4…7E2AF`，ADR006 `6E16EA…AF2E3`。
- 源码清单 `ec502edd8d9edea2470ca57841c79ae82eeee820b5bc759eb05237d70bd911a4`（Debug/Release 同源）。

## 2. E4-A～E4-F 覆盖

### E4-A 资源预算极限
- `e4_wire_budget_exact_over_and_recovery`：`max_wire = 单批 wire`；该批在 in-flight 时恰好占满预算，下一批 `CapacityExceeded`（不耗序号）；drain 后同批可再次 admission。
- `e4_memory_budget_exact_over_and_recovery`：`max_memory = sizeof(JournalBatch)+records.capacity()*sizeof(JournalRecord)+Σpayload.capacity()`；同样 exact→over→recovery。
- 结合既有 admission 专项（capacity/wire/memory exact-over、QueueFull 不耗序号、多 in-flight、double/forged complete、CounterExhausted uint64 边界）。
- 说明：worker 单 in-flight；峰值 pending = capacity+1 = 9（1 in-flight + 8 queued）。CounterExhausted 在 worker 级需 uint64 max，不可注入（类型/源码证据）；由 admission 层覆盖。

### E4-B 持续运行与组合负载
- `e4_sustained_bursts_bounded`：capacity=8，20 个周期性 burst；每 burst 1 in-flight + 8 queued（9 accepted）+ 1 QueueFull。
- 实测：attempted 200、accepted/processed/durable/acked **180**、QueueFull **20**（不耗序号）；Peak queued **8**、Peak in-flight **1**、Peak pending **9**；Peak wire/memory = 9×batch（≤ 配置 1 MiB）；最终 queued/in-flight/wire/memory **全 0**，close=1；ACK accepted 20；`snapshot_version` 单调；全程 < 20s 上界（Debug ctest 实测 ~0.02s，不作为生产延迟 SLA）。
- 每 burst drain 后读 Snapshot、核对 `durable==processed`、Boundary→last 对应、ACK 最新 durable。

### E4-C 生命周期边界
- 复用：stop 空/重复、stop_for 超时、Timeout→Retry→Join、阻塞 sync/write 下 stop、Faulted 后 stop、CloseFailed/CloseUnknown、未观察 fail-stop death test。
- **P2-1**：stop_for 超时不谎报 Joined（`timed_out/!joined/!closed/!ok`、close=0）；释放受控 I/O 后 stop→joined/closed；真实 OS I/O 永久挂起仍可能析构无界等待（未以 detach/取消掩盖）。
- **P2-2**：生产路径仅 Owner 调用 `admit/snapshot/acknowledge/stop`；Worker 线程只执行内部 publish 与测试 hook（默认空）。未发现生产 self-join 路径；不因历史 P2 直接豁免（复核结论仍为测试 seam 风险）。
- **P2-3**：所有 seam 默认空、`if(hook)` 守卫；本轮未新增运行时外部注入入口；编译期隔离未实施（需独立影响分析）。

### E4-D 组合故障
- 新增：`e4_queue_full_then_stop_drains`（队列满时 stop 仍 drain 全部 9 条、close=1、queued/in-flight 归零）、`e4_faulted_stop_for_joins`（Faulted 后 stop_for 立即 joined/closed、!ok、close=1）。
- 复用 E2/E3：write failure+队列残留、sync failure+旧 durable、Fault+ACK/Snapshot、StopFor 超时+后续 join、Close 失败+ACK 旧 durable、Published Durable+未 ACK+崩溃。

### E4-E 异常安全与并发不变量
- `acknowledged <= durable <= written <= writer_produced <= admitted` 在持续运行每 burst 断言；Boundary（last_written/last_durable/last_acknowledged）与 sequence 对应。
- P1-1 prepare→nothrow commit、ACK 两阶段提交、Fault close-first、Admission close→Faulted 线性化、ACK 零 I/O 均由既有 D2/D3/E2 证据覆盖并回归通过。

### E4-F 架构保护
- C2 Writer、C3-B Admission、C3-C Worker、C3-D Snapshot/ACK、JournalFile 格式、V1.1、ADR001–010、CoreLoop/OMS/Risk/Funds/LocalDispatchGate 均无未授权语义修改（protected diff 为空）。
- 新测试仅用临时文件、确定性 Gate/latch、10s/20s 超时与资源清理；E3 crash 场景复用既有 test-only child probe，无 Recovery 语义。

## 3. 独立执行结果（真实退出码）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **565/565 PASS**；aggregate 563 / 0 failed / 96,802 | `evidence-local/2026-12-06-m1d-c3e4/`（exit 0） |
| Release CTest | **565/565 PASS**；aggregate 563 / 0 failed / 96,818 | `…-c3e4-release/`（exit 0） |
| MSVC ASan CTest | **565/565 PASS**；aggregate 563 / 0 failed / 96,812；stderr 0、无 marker | `…-c3e4-asan/`（exit 0） |

专项：E4 5/5、E2 14/14、E3 crash 8/8、Worker 69/69、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker death 1/1；/W4 /WX 零告警。ASan Parent 与 crash child 均依赖 `clang_rt.asan_dynamic-x86_64.dll`。TSan 未执行（MSVC 无可用 TSan）。

## 4. 风险分级

- **P0/P1：无。** 未发现预算突破、虚假 durable、Boundary/sequence 分叉、Faulted 后成功 Admission、double complete、UAF/死锁/重复 close、原始异常丢失、ACK 越界。
- **P2**：stop_for 真实 OS 永久挂起时析构仍可能无界等待；无 self-join guard（生产路径不可达，测试 seam 风险）；测试 seam 位于生产 config（默认空）；真实磁盘耗尽/断电/硬件缓存不可验证；TSan 未执行。
- **P3**：ACK 规则与 C2 重复；`snapshot_version` 为进程内标记非持久化证书；崩溃 probe 仅进程级终止。

## 5. 未验证的真实 OS/硬件风险

真实磁盘耗尽、突然断电、torn write 物理行为、文件系统崩溃一致性、硬件缓存真正落盘、内核崩溃：**未验证**。本轮进程级崩溃与注入仅在已批准 Windows 文件契约与模拟边界内成立。

## 6. 结论

异步 Journal 在已批准资源上限内运行；正常、持续负载与组合故障下保持单 Writer、有界 Admission/Queue/Wire/Memory、正确 in-flight token、Boundary/sequence 一致、durable 仅 sync 后发布、ACK 仅确认已发布 durable、close-first、Stop/Join 正确、未观察故障 fail-stop。**具备 C3-E 最终独立验收条件。**

**PASS**（C3-E4 阶段完成；不自动封板 C3-E，不进入后续阶段）。
