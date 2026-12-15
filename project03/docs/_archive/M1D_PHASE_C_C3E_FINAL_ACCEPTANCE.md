# M1D Phase C C3-E Final Independent Acceptance

日期：2026-12-06（Asia/Tokyo）。本轮只读审查 + 独立全新构建执行 + 分级；未改生产源码/测试/CMake/C2/C3-D/JournalFile/V1.1/ADR/Core/OMS/Risk/Funds，未 commit/push/reset/clean，未进入 Recovery/Dispatch Gate。

## 1. Git 基线 / 工作区

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 工作树：C3-C P1、C3-D2/D3、C3-E2/E3/E4 的未提交成果；`.idea/` 与历史文档未跟踪。
- 本轮新增测试/证据不在生产路径。protected source/ADR tracked diff 为空。
- 源码清单 `ec502edd8d9edea2470ca57841c79ae82eeee820b5bc759eb05237d70bd911a4`（Debug/Release 同源；与 E4 一致，无漂移）。

## 2. E1 契约 → E2/E3/E4 证据映射

| E1 故障域 | 主要证据 |
|---|---|
| A Admission/Queue/预算 | admission 16 专项；E2 budget interleaving/residue；E4 wire/memory exact-over-recovery、QueueFull+Stop |
| B Append/Write | E2 short/zero/partial write、bad_alloc、runtime io exception、hook bad_alloc；C2 partial write/trailer |
| C Sync | E2 flush error/throw、sync failure+snapshot/ACK、StopFor during sync；C2 sync failure |
| D Fault/Stop | C3-C 六类 fault 出口、close-first、stop/stop_for、death 3 场景；E4 faulted stop_for/double stop |
| E 真实 Win32 | E2 `Win32FaultIo` 真实 Create/Write/Flush/Close + sentinel 注入；ACK 零 I/O `Win32CountingIo` |
| F 崩溃窗口 | E3 8 场景 child probe + 只读 decoder 扫描 |
| G 资源/持续负载 | E4 20 burst/180 accepted/20 QueueFull/峰值/归零 |

## 3. 核心源码核查（行号）

- **Admission 预算**：`journal_admission.cpp:23-34` `memory_size` 计入 `sizeof(JournalBatch)` + records 容量 + payload 容量；`:49` `max_pending=capacity+1`；`:118-132` QueueFull/`Wire`/`Memory` 检查；`:150-168` try_push 失败回滚 produced/next_batch/预算；`:174-187` take 移入 in-flight；`:188-202` token 唯一定位 complete；`:203-209` close 幂等。`bounded_queue.hpp:15-70` 固定 `slots_`（预分配 1..65536），不增长。
- **Durable 发布**：`journal_writer.cpp:33-84` append 仅推进 written；`:85-108` sync 成功才推进 durable（`durable==written` 时 no-op）；`journal_file_win.cpp:136-159` 零进度重试上限、`:220-229` sync、`:230-258` CloseFailed/CloseUnknown。
- **异常原子发布**：`journal_worker.cpp:86-101` 锁外 prepare（可抛）→锁内 nothrow move 提交 sequence/boundary/version；`:97-98` 使用已 `static_assert` nothrow 的 `optional<Boundary>` move。
- **Snapshot/ACK**：`:306-326` 单 `state_mutex_` 组合 admitted/written/durable/last_*；`:329-356` ACK 优先级与 C2 一致，`:351-355` 两阶段提交（先 copy 后 nothrow emplace+scalar）。
- **Fault close-first**：`:109-121` 先 `admission_.close()` 再置 Faulted；admit 在 state 锁内完成 admission（`:74-83`）。

## 4. 资源上界 / 峰值 / 最终结算（E4 实断言）

capacity=8、max_pending=9；20 个 burst：attempted 200 → accepted/processed/durable/acked **180**、QueueFull **20**（不耗序号）；Peak queued **8**、Peak in-flight **1**、Peak pending **9**、Peak wire/memory = 9×batch（≤ 1 MiB）；最终 queued/in-flight/wire/memory **全 0**、close=1；ACK accepted 20；`snapshot_version` 单调；Debug ctest ~0.02s（远低于 20s 上界）。wire exact = 308B/单批；memory exact 由同一 `memory_size` 公式构成。`journal_worker_tests.cpp:1644-1825` 断言上述边界。

## 5. Durable / Snapshot / ACK 一致性

- 恒等式 `acknowledged <= durable <= written <= writer_produced <= admitted` 在 D3 并发读者与 E4 每 burst 断言；Boundary 与 sequence 同版本；P1-1 prepare→nothrow commit 已验证（红 5/6、绿 6/6、独立复核）。
- append 不提前发布 durable；sync 失败不伪造；Fault/Stop 不回退；ACK 仅接受已发布完整 boundary，优先级与 C2 差分一致；ACK 零真实 Win32 I/O、不授予发送；`snapshot_version` 明确为进程内标记，非持久化证书。

## 6. 崩溃后可观察事实（E3 独立复核）

8 场景均真实子进程：marker 检查点 → Parent `TerminateProcess(0xC3E0)` + `WaitForSingleObject` 确认退出 → 仅以文件为输入只读扫描。文件大小：admission-only 192B；partial record 405B；partial trailer 446B；整批 500B。半记录/半 trailer 均 0 完整 batch（stop@192，Truncated/Checksum）；整批可解码但 checkpoint 证明 Flush 未调用；sync 后 publish 前、durable 已发布未 ACK、ACK 后崩溃三者文件字节相同（ACK 零持久化）；queued_residue 仅 batch1。identity/epoch 全部校验。

## 7. Fault / Stop / StopFor 生命周期

- stop_for 超时：`timed_out/!joined/!closed/!ok`、close=0；释放受控 I/O 后 stop→joined/closed；Faulted 后 stop_for 立即 join；重复 stop close=1；close-first 未回归；未观察 fault death test（3 场景）通过；原始 hook 异常经 `exception_ptr` 保留，io 异常按 JournalFile 边界映射（如实区分）。

## 8. 本轮全新实测（未复用 E2/E3/E4 日志）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **565/565 PASS**；aggregate 563 / 0 failed / 96,812 | `evidence-local/2026-12-06-m1d-c3e-final/`（exit 0） |
| Release CTest | **565/565 PASS**；aggregate 563 / 0 failed / 96,818 | `…-c3e-final-release/`（exit 0） |
| MSVC ASan CTest | **565/565 PASS**；aggregate 563 / 0 failed / 96,806；stderr 0、无 marker | `…-c3e-final-asan/`（exit 0） |

专项：E2 14/14、E3 8/8、E4 5/5、Worker 69/69、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 40/40、Ingress/Adapter 47/47、death 1/1；/W4 /WX 零告警。ASan Parent 与 crash child 均依赖 `clang_rt.asan_dynamic-x86_64.dll`。

## 9. 缺陷分级

- **P0/P1：无。** 未发现虚假 durable、ACK 越界、Boundary/sequence 部分发布、预算突破、Faulted 后成功 Admission、双重 Complete、可达 UAF/死锁、原始异常丢失、不完整记录被当完整 batch。
- **P2**：stop_for 真实 OS 永久挂起时析构仍可能无界等待；无 self-join guard（生产仅 Owner 调 stop，Worker 无可达自 Join，风险限于测试 seam 误用）；测试 seam 位于生产 config（默认空、`if(hook)` 守卫、无外部运行时注入、无锁序变化）；真实介质/掉电不可验证；TSan 未执行；未做长期 Soak/P99。
- **P3**：ACK 规则与 C2 重复；`snapshot_version` 非持久化证书；crash probe 仅进程级终止。

## 10. 未验证的真实 OS/硬件风险（明确非本阶段证据）

磁盘耗尽、物理掉电、torn write、文件系统崩溃一致性、内核崩溃、硬件写缓存真正落盘、TSan、正式长期 Soak、生产 P99/P99.9 延迟：**均未验证**。它们属 C3-E 明确排除的进程级边界，不构成本阶段封板阻断；但在真实持久化/恢复/生产 SLA 声明前必须另行验证。E4 的 200 次 burst 仅证明受控有界行为，不是 Soak 或 SLA 证据。

## 11. 结论

C3-E 的故障矩阵、资源界限、崩溃可观察事实与生命周期契约均有真实源码/测试/独立执行证据；无 P0/P1 或未解决的正式契约违反；超出证据范围的物理/OS 风险已明确隔离，未作可靠性承诺。

**具备 C3-E 正式封板条件**（建议封板；实际审批待授权）。**PASS**

## 12. 下一阶段建议

建议在获得独立授权后，先启动 Recovery / JournaledDispatchGate 的**设计**阶段，并以本轮明确列出的未验证物理风险为输入约束；在 Recovery 设计完成前不得宣称 RecoveryCertificate 或授予真实发送资格。
