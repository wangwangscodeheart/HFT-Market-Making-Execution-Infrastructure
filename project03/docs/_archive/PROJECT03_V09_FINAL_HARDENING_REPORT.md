# PROJECT 03 V0.9 Final Engineering Hardening Report

日期：2026-12-15（Asia/Tokyo）  
任务编号：`M1D-R4-V09-FINAL-HARDENING`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
基线：V0.9 commit `a181a3fa7e1622ec989c6b891ce8f8b6dbc235a9` / tag `project03-v0.9-localsim-conditional-sealed`  
性质：最终安全审查、性能复核、压力测试、工程整理与文档收口。**未接入真实 CTP；未签发有效 RecoveryCertificate；未修改生产安全契约；未 push/reset/clean。**

---

## 0. 最终结论

**最终结论：CONDITIONAL PASS。**

- 沿 CoreLoop → Risk/OMS → Coordinator/Worker → Replay → Reconciliation → JournaledDispatchGate → LocalSim Runtime 调用链未发现新的可达 P0/P1。
- V0.9 生产/测试源码基线保持不变；本轮实质改动为 Demo 压测模式、README 与最终报告。
- 压测 512 cycles：1024 accepted orders、512 risk rejections、512 duplicate fills、0 failures；订单 P50≈0.98ms、P99≈1.61ms；短时 CPU 约 134%（含并行 Worker/Core），峰值工作集约 5.05MB。
- 空闲 Probe 2s CPU=0；高负载/空闲均未发现资源泄漏或无界增长。
- 763/763 三配置证据与源码一致（本轮未修改生产/测试源码）；Demo Debug/Release 重新构建运行通过。
- V0.9 仍是模拟交易系统，不是生产实盘系统；真实 CTP、生产受信身份、有效证书、真实外部对账、TSan/掉电/Soak 仍移交 V1.0。

---

## 1. 安全审查发现与实际修改

### 1.1 审查范围

- `core.*`、`oms.*`、`risk.*`、`positions.*`、`funds.*`、`ledger.*`
- `journal_coordinator.*`、`journal_worker.*`、`journal_*`
- `core_replay.*`、`r3_*`
- `journaled_dispatch_gate.*`、`local_sim_journaled_runtime.*`、`local_sim.*`

重点核对：Durable/ACK → claim 顺序、Kill/claim 线性化、重复 claim/commit、UnknownSend/未知 commit、Generation/Fence、Worker 失败、容量/OOM、崩溃恢复/Replay。

### 1.2 发现

1. **无新的生产/测试代码 P0/P1**。
   - Gate 仍为单 mutex 线性化；模拟授权/生产 endpoint/Journal ACK/durable/decision boundary/Kill/Latch/Generation/Fence 检查保持 fail-closed。
   - Runtime 的新增 timing 字段不改变控制流；无新线程、无无界容器。
   - Replay/Gate/Runtime 的崩溃恢复与边界行为与 V0.9 一致。
2. **Demo 压测 Harness 缺陷（已修复）**：
   - 初版 `--stress` 跨批次复用全局 `CancelActionId`，但每个新 Runtime 的 CoreLoop cancel 序列从 1 重新开始，导致第二批起 CancelReport action 不匹配本地取消 ID，CoreLoop 进入冲突/停止状态，出现非生产性失败。
   - 修复：压测批次内使用本批次本地取消序列（`CancelActionId{instance, index+1}`）；每批 20 cycles，避免 Gate 64 槽被 buy/sell/cancel 三 permit/cycle 提前耗尽。修复后 `stress 512` 0 failures。
   - 这是测试/Demo 驱动问题，不是生产 Gate/CoreLoop 逻辑缺陷。
3. **V0.9 等待优化复核**：
   - 当前 `journal_coordinator.cpp` 为 2ms yield 自旋 + 1ms 回退；未改变持久化格式、Flush、ACK 或写序。
   - 高负载 CPU 约 122–134%（含 Core/Worker 并行），空闲 Probe 2s CPU=0；未发现空闲忙等。
   - 未引入新的事件通知/Worker API 变更；当前收益已在 V0.9 基线确认（Journaled Order P50 63ms → ~1ms），本轮不再扩大改动范围。

### 1.3 本轮实际修改文件

| 文件 | 修改 |
|---|---|
| `project03/README.md` | 更新为 V0.9 面向 C++ 工程师的项目说明；架构图、模块、数据流、恢复/门禁、构建/Demo/Benchmark/Stress、性能基线、测试矩阵、真实限制 |
| `project03/tests/r4_localsim_demo.cpp` | 增加 `--stress N` 短时压力测试模式（连续报价/撤单、部分/完全成交、重复成交、风险拒绝）；修复批次取消 action 序列与批次容量 |
| `project03/docs/PROJECT03_V09_FINAL_HARDENING_REPORT.md` | 本报告 |

未修改 CoreLoop/OMS/Risk/Funds/Position、Journal 格式/写序、Gate 安全契约、R2/R3 封板源码或测试源码；未修改 `.idea/`、`test_header_compile.cpp`。

---

## 2. 性能分析（Release）

### 2.1 分段定位

V0.9 上轮已建立分段测量：Journaled Order P50≈63.0ms 时，`bench_flush_total` P50 仅≈1.85ms、写≈1.59ms；`journal_input`/`report_journal` 各≈31.5ms，根因是 `JournalCoordinator::wait_durable/acknowledge` 的 `sleep_for(1ms)` 在 Windows 默认定时器量化下约 15.6ms/次。V0.9 已改为 2ms yield 自旋 + 1ms 回退。

优化后 Release（同条件、n=1024）分段 P50：

| 分段 | P50 | 说明 |
|---|---:|---|
| Journaled Order total | ≈1.01ms | 含 SubmitOrder + WorkingReport；n=1024 |
| journal_input | ≈492μs | 订单 Input/Decision Durable/ACK 路径 |
| report_journal | ≈493μs | WorkingReport Input/Decision 路径 |
| flush_total | ≈649μs | 4 次/订单真实 FlushFileBuffers |
| write_total | ≈206μs | 文件写 |
| gate_update/enqueue/claim/commit | <1μs | 单 mutex 固定数组 |
| LocalSim venue_call | ≈5.7μs | 同步模拟对手方 |

结论：优化后主要耗时是 4 次真实 FlushFileBuffers（约 0.65ms P50）与 Journal/Worker 编码/等待；保留当前有界自旋方案，未进一步改 R2 持久化协议或引入新通知 API。  
后续更高收益若需要，应在 V1.0 独立评估 JournalWorker/Coordinator 的显式条件变量/事件通知，不能在无收益证明下扩大 R2 修改。

### 2.2 CPU、内存与稳定性

| 指标 | 实测 |
|---|---|
| 空闲 Probe（2s） | CPU≈0s / 0% |
| `--bench` 1024 orders + 1M Core | wall≈2.85s，CPU≈3.48s，≈122% |
| `--stress 512` | wall≈2.98–3.37s，CPU≈4.03s，≈134% |
| Stress 峰值工作集 | ≈5.05MB（进程采样峰值） |
| 空闲/持续资源 | 无发现无界增长；Gate 固定 64 槽，队列有界 |

未单独采集线程上下文切换计数与每条 ACK 唤醒延迟分解；现有分段（journal_input/report_journal）与 Worker/Coordinator wait 机制为间接证据。此限制如实登记为 P3。

### 2.3 Stress 512 实测（Release，短时负载，不是 Soak）

```text
stress_cycles=512 stress_accepted_orders=1024 stress_risk_rejections=512
stress_duplicate_fills=512 stress_failures=0 stress_elapsed_s=2.98–3.37
stress_order  n=1024 p50≈981.8us p95≈1253.3us p99≈1606.9us p999≈19226us max≈20050us throughput≈343/s
stress_cycle  n=512  p50≈5430.5us p95≈6178.5us p99≈22372.4us
```

覆盖：连续双边报价、部分/完全成交、撤单、重复成交去重、风险拒绝、批次 Runtime 重启、Journal/Replay 循环。未将其称为长期 Soak 或生产 SLA。

---

## 3. 工程整理与展示

- `project03/README.md` 重写为面向 C++ 交易系统工程师的现行说明，包含 Mermaid 架构、模块职责、完整交易数据流、Journal/恢复机制、安全发送门禁、Windows/MSVC 构建、Demo/Benchmark/Stress 命令、性能数据与环境、测试矩阵及真实限制。
- 未引入 GUI/Web、真实 CTP、伪造实现或新策略。
- README 明确区分：V0.9 模拟交易系统 vs V1.0 生产能力；不宣称实盘就绪。

---

## 4. 测试与验收

- 生产/测试源码本轮未变；复用 V0.9 封板后有效的三配置证据：
  - Debug 763/763 PASS；Release 763/763 PASS；MSVC ASan 763/763 PASS；`/W4 /WX` 零告警；无 ASan marker。
  - R4 专项 7/7；相关专项 159/159。
- 本轮 Demo 重新构建并运行：
  - Debug `p03_r4_localsim_demo.exe`：exit 0，默认闭环输出与 V0.9 记录一致。
  - Release `p03_r4_localsim_demo.exe --bench` / `--stress`：exit 0。
- 证据：`project03/evidence-local/r4/20261214_*`、`project03/evidence-local/r4/20261214_release/demo_stress512_release.log`、`evidence-local/v091/`。

---

## 5. P0/P1/P2/P3

### P0

无。无真实 CTP/生产证书/生产 Gate 放行；无自动重试或绕过。

### P1

无未解决 P1。修复的 stress 失败仅为 Demo 测试 Harness 的取消 action ID/批次容量问题；不影响生产/测试契约。

### P2

1. 真实 CTP SDK/只读/发送适配与测试环境缺失；`SdkUnavailable` 保留。
2. 有效 RecoveryCertificate、生产受信身份、真实外部对账、EmergencyCancel 特殊路径未实现。
3. R2 Coordinator 采用有界 2ms 自旋等待；高负载 CPU 约 122–134%，未实现事件通知级唤醒；当前收益和限制已记录，未扩大 R2 修改。
4. 无 TSan、真实掉电、长期 Soak、生产 SLA；P99.9 在 1024 样本下尾部有限。
5. 热路径 allocator 计数、线程上下文切换计数未单独采集；Gate 无动态分配由代码审查支持，但 Core/Coordinator/Journal 既有分配未逐项量化。
6. 压力测试为 512 cycles 短时负载，不是长期稳定性结论。

### P3

- README/Demo/报告是本轮主要变更；无新生产功能。
- Stress 的批次 cancel action ID 修复已回归验证；建议后续压力工具显式记录本地 cancel ID（Runtime API 可再暴露，但本轮不改生产接口）。
- 默认 Demo 临时 Journal 未自动清理（可 `--journal` 指定）。
- TimingIo/分段计时仅 Demo 测量，不进入生产路径。

---

## 6. Demo 使用方式

```powershell
cd project03
.\build\Release\p03_r4_localsim_demo.exe
.\build\Release\p03_r4_localsim_demo.exe --bench
.\build\Release\p03_r4_localsim_demo.exe --stress 512
.\build\Release\p03_r4_localsim_demo.exe --journal .\demo.journal
```

完整说明见 `project03/README.md` 与 `project03/docs/PROJECT03_V09_FINAL_DELIVERY_REPORT.md`。

---

## 7. 最终工程能力边界

**可宣布（V0.9）：** C++20 模拟交易系统、确定性 CoreLoop、OMS/风险/持仓/资金、Journal 持久化、条件性内部崩溃恢复、模拟外部对账、安全发送门禁、LocalSim 业务闭环、可运行 Demo/Benchmark/Stress 与初始性能基线。

**不可宣布：** 真实 CTP/实盘交易、生产可信 RecoveryCertificate、真实外部账户对账、未验证 EmergencyCancel、物理掉电安全、TSan、长期 Soak、生产 SLA。

---

## 8. Git 收口

本轮为 V0.9 文档/Demo 压力工具硬化，不修改生产契约。计划显式暂存：

- `project03/README.md`
- `project03/tests/r4_localsim_demo.cpp`
- `project03/docs/PROJECT03_V09_FINAL_HARDENING_REPORT.md`

- commit：`milestone(project03): finalize V0.9 engineering hardening`
- annotated tag：`project03-v0.9.1-hardened`
- 保留 V0.9 tag `project03-v0.9-localsim-conditional-sealed`；不覆盖 R2/R3/V0.9 tag；不 push/reset/clean/force。
- 最终 commit/tag 精确对象 ID 记录在 tag 消息及 `project03/evidence-local/v091/seal_objects.txt`（本报告包含在 commit 内，避免自引用）。

---

## 9. 最终判定

**CONDITIONAL PASS。**

本轮完成安全复核、性能诊断复核、CPU/内存/短时压力验证、Demo 压测工具修复、README 与最终报告收口；无未解决 P0/P1。V0.9 模拟交易系统可交付展示与继续 V1.0 工程化，生产实盘能力仍需真实 CTP/受信身份/证书/外部对账/掉电/并发验证。完成后停止全部新增开发。
