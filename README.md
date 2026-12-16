# C++20 低延迟交易执行与故障恢复基础设施

**HFT Market Making & Execution Infrastructure（PROJECT 03）**

> **V0.9 当前交付：LocalSim 模拟交易系统。** 本项目是 C++20 买方执行层模拟交易系统，**不是**生产实盘系统：未接入 CTP SDK，不支持真实账户登录、真实行情与真实报单/撤单；生产 `JournaledDispatchGate` 在没有有效 `RecoveryCertificate` 时保持永久关闭。
>
> **V0.9.2 封板后并发正确性补丁已封板（FINAL PATCH PASS — PROJECT 03 SEALED，限定补丁范围）**：同步 `JournaledDispatchGate` 共享诊断状态，新增并发边界测试与 Linux TSan 门禁（基线复现数据竞争、修复后 clean）；历史标签与历史性能数据保持不变。

## 项目简介

PROJECT 03 实现了一套可确定性重放、可持久化、可故障恢复的交易执行基础设施。设计重点是业务正确性、确定性、资源有界性与可解释的性能稳定性，其次才是延迟与吞吐。V0.9 交付覆盖：

- 单写者确定性核心 `CoreLoop`（候选状态复制/校验/提交，异常安全优先于极限吞吐）。
- OMS、风险控制、资金覆盖与四桶持仓。
- 追加式 Journal 与 Durable/ACK 持久化边界。
- Journal 前缀扫描、确定性 Replay 与条件性内部崩溃恢复。
- 受控模拟外部证据与对账（`FakeSource` + 纯判定 `Candidate`）。
- Fail-Closed 交易发送门禁 `JournaledDispatchGate`。
- `LocalSim` 模拟对手方完整交易闭环。
- 可运行的 Demo、Benchmark、Stress、Soak 与只读诊断探针。

## 核心性能与可靠性成果

| 验证指标 | 实测结果 |
|---|---|
| CoreLoop 纯内存空状态 P50 / P99 | 0.5µs / 0.7µs |
| CoreLoop 吞吐量 | 约 185 万次 Step/s |
| 含持久化模拟订单 P50 / P99 | 1.01ms / 1.69ms |
| Benchmark 重复验证 | 12 轮独立进程测量 |
| 持续运行验证 | 30 分钟受控负载 |
| 接受模拟订单 | 45,760 笔 |
| Journal Replay | 1,174/1,174 成功 |
| 非预期业务失败 | 0 |
| 资源稳定性 | 句柄恒定，无持续内存增长 |
| 全量自动化测试（V0.9.2 补丁后） | Debug / Release / ASan 各 771/771 PASS |
| 并发诊断专项（V0.9.2） | `last_reason_` 同步修复；Linux TSan 基线 red / 修复 green；并发探针 20/20 PASS |
| GitHub Actions | PASS（Windows MSVC + Linux TSan Gate） |

- Benchmark 数据为受控 Release 环境下的跨轮中位数。
- CoreLoop 数据仅代表空状态纯内存路径。
- Journaled Order 包含四次真实 `FlushFileBuffers`，不包含真实交易所网络延迟。
- 30 分钟持续运行采用分批 Runtime 生命周期切换，不代表生产级长期 Soak。
- 详细尾延迟、状态规模敏感性与环境波动数据（含不利样本与未确认项）保留在 [PERFORMANCE.md](project03/docs/PERFORMANCE.md) 与 [PERFORMANCE_STABILITY_REPORT.md](project03/docs/PERFORMANCE_STABILITY_REPORT.md)；机器可读验收证据见 [performance-stability-evidence.json](project03/docs/acceptance/2026-12-15-performance-stability-evidence.json)。

## V0.9 当前交付状态

- **V0.9.2 补丁（2026-12-16）：Post-Freeze Concurrency Correctness Hardening — FINAL PATCH PASS — PROJECT 03 SEALED（补丁范围）。** 修复 `JournaledDispatchGate::enqueue_production()` 与 `enqueue_simulation()` 前置拒绝分支未持 `mutex_` 写 `last_reason_` 的数据竞争；完整入队路径统一在同一 `mutex_` 临界区；`LocalAdapterSession::ingress_snapshot()` 显式要求 owner 线程。生产 fail-closed、Kill/Claim/Commit、Durable/ACK、Evidence Fence 与代际契约未改变。新增并发测试、Linux TSan 专项 CI（基线 `5fcc3a2` 复现竞争，修复后 clean）、完整验证 771/771 PASS（Debug/Release/ASan）；性能影响与证据见 [CONCURRENCY_HARDENING_REPORT.md](project03/docs/CONCURRENCY_HARDENING_REPORT.md) 与 [2026-12-16-concurrency-hardening-evidence.json](project03/docs/acceptance/2026-12-16-concurrency-hardening-evidence.json)。历史性能基线与 2026-12-15 性能稳定性证据未被覆盖。
- **状态：V0.9 模拟交易系统，整体 CONDITIONAL PASS（条件性通过）。**
- 性能稳定性专项在受控 Release 条件下通过（详见上方「核心性能与可靠性成果」及性能报告）。
- 此前验收记录中较慢的单次测量（CoreLoop P50 3.1µs、Journaled Order P50 4.9ms、Flush P50 1.9ms）在相同源码与 Release 配置下**未复现**；受控实验表明其与外部 CPU/磁盘竞争及调度条件一致，而非正式业务源码回归；精确原因因缺失当时测量证据标记为未确认。
- V0.9 业务契约、Journal 格式、Durable/ACK 边界、Fail-Closed 门禁、Dispatch Gate 约束未被削弱；`/W4 /WX` 零告警。

## 系统架构图

```mermaid
flowchart TD
    A["ReferenceMark / Quote Strategy"] --> B["JournalCoordinator.submit"]
    B --> C["Input 编码 → Admission Queue（有界）"]
    C --> D["JournalWorker：Write + FlushFileBuffers"]
    D --> E["Input Durable + ACK"]
    E --> F["CoreLoop.step (单写者候选事务)"]
    F --> G["Risk / OMS / Position(四桶) / Funds / Ledger"]
    G --> H["TxDecision 编码 → Worker → Decision Durable + ACK"]
    H --> I["JournaledDispatchGate (单 mutex 线性化)"]
    I --> J["LocalSimVenue (模拟对手方，仅 p03.localsim.v1)"]
    J --> K["Working / Terminal / Trade / Cancel Reports"]
    K --> B
    B --> L["Append-only Journal (.journal)"]
    L --> M["Journal Scan / Deterministic Replay"]
    M --> N["CoreState 重建与 StepResult/Digest 校验"]
```

## 核心业务数据流

```text
逻辑时间/行情参考
  → 策略产生 SubmitOrder / Cancel / ReferenceMark
  → JournalCoordinator 持久化 Input（Durable + ACK）
  → CoreLoop::step（单写者，校验输入并生成 Decision）
  → JournalCoordinator 持久化 Decision（Decision Durable）
  → JournaledDispatchGate 校验 ACK/durable/decision/evidence fence/kill/latch/容量
  → LocalSimVenue 接收委托 / 成交 / 撤单
  → LocalSim 回传 WorkingReport / TradeReport / CancelReport / TerminalReport
  → 上述回报再次经 Journal Durable/ACK + CoreLoop 更新 OMS/持仓/资金
  → 正常退出后由只读 Scanner + Replay 验证 Journal 自洽性
```

## 主要功能

- **确定性单写者核心**：`CoreLoop::step(event, logicalTime)` 是唯一业务写入口；其他模块只读取 const 视图。
- **OMS / Risk / Position / Funds**：
  - OMS 四状态订单机与分项数量（Booked / Suspense / Possible / Released / Unresolved）。
  - 风险预分配、订单/持仓/总仓上限、价格偏离、报单频率与自成交检查。
  - 四桶持仓：`LongToday / LongYesterday / ShortToday / ShortYesterday`。
  - 资金覆盖证据与资源守恒；外部观察仅接受显式受限 `fixture` 形状。
- **Journal 持久化**：追加式文件；批次与记录带 CRC32；Win32 `FILE_FLAG_WRITE_THROUGH`；`Durable`（写入并完成 `FlushFileBuffers`）与 `ACK` 前缀分离。
- **Coordinator / Worker**：有界 Admission Queue；`Input Durable/ACK → step → Decision Durable` 线性化；Worker 失活/故障时 fail-closed。
- **Crash Recovery / Replay**：只读前缀扫描；从 Journal 内 Recovery Marker 的 Config/Anchor 重建隔离 `CoreLoop`；逐事件比较 `StepResult`/StateDigest；支持真实子进程终止后的跨进程恢复验证。
- **Reconciliation**：受控 `FakeSource` 外部证据；纯判定 `Candidate`，不能作为发送授权或伪造生产信任。
- **Fail-Closed Dispatch Gate**：`JournaledDispatchGate` 单 mutex 串行化 Enqueue/Claim/Commit/Kill 与共享诊断状态；固定 64 槽；生产 endpoint 无有效 `RecoveryCertificate` 时永久关闭。
- **LocalSim 闭环**：模拟对手方、Journal 化订单/撤单/成交回报、Replay 校验；绑定 `p03.localsim.v1` profile/session，不能触达真实 CTP。
- **Demo / Benchmark / Stress / Soak / Diagnostics**：可运行 `p03_r4_localsim_demo`、`--bench`、`--stress N`、`--soak N`；只读诊断探针位于 `project03/diagnostics/`。

## 模块与目录说明

```text
README.md                      本中文项目说明
.github/workflows/ci.yml       GitHub Actions（windows-2022 / MSVC）
project03/
  CMakeLists.txt               C++20 / MSVC / GCC / Clang 构建入口
  include/p03/                 公共头文件（Core、OMS、Risk、Funds、Journal、Gate、Replay、R3、R4）
  src/                         正式业务与持久化源码
  tests/                       CTest 用例与崩溃/故障探针；`r4_localsim_demo.cpp` 含 Demo/Stress/Soak
  diagnostics/                 性能只读诊断探针（Core 路径/状态/归因/分配/队列等）
  examples/                    Demo 与导出示例
  scripts/                     构建与证据采集脚本（PowerShell/Node/Python）
  docs/                        正式工程文档
  docs/acceptance/             精简机器可读验收证据（JSON）
  build/（忽略）               本地构建输出
  evidence-local/（忽略）      本地原始日志与临时证据
demos/                         历史 JS/HTML 工作台可视化代码
```

## 关键架构设计

- **候选事务状态**：`CoreLoop::step` 复制 `CoreState` 与 ID 序列，校验、执行业务并 `recompute`/`invariant` 后通过 `swap` 提交；异常安全优先于最小拷贝成本。状态规模受 `CapacityLimits` 约束。
- **有界资源**：Admission Queue、Gate 固定 64 槽、LocalSim 容量、订单/成交/隔离区/观察区上限均显式受限；不使用无界队列。
- **明确失败语义**：风险拒绝、Journal 失败、Worker 故障、门禁不匹配、容量耗尽均不产生发送授权；不自动重试未知调用。
- **可解释的等待策略**：`JournalCoordinator` 等待 Durable/ACK 时前 2ms `yield` 自旋，之后回退 1ms sleep；保留超时与故障检测。该策略在正常负载下稳定；高 CPU 过载/定时器量化下会放大尾延迟（见性能文档）。
- **Windows 调度边界**：项目不设置实时优先级、不改变系统电源计划、不默认绑定 CPU affinity；操作系统调度与存储 I/O 导致的尾延迟属于环境边界，不被包装为硬实时保证。

## Journal 持久化与恢复机制

### 持久化

- 文件格式由 `journal_format` 定义：Header、批次 Header/Trailer、记录与 CRC32；业务记录由 `business_journal_codec` 编码。
- `JournalWriter` 按批写入，`JournalFile` 经 Win32 API 打开 `FILE_FLAG_WRITE_THROUGH` 并执行 `FlushFileBuffers`。
- `JournalCoordinator` 对每个业务事件执行：
  1. Input 编码 → Admission Queue → Worker 写入并同步 → **Input Durable + ACK**；
  2. `CoreLoop::step`；
  3. Decision 编码 → Worker 写入并同步 → **Decision Durable + ACK**（可选 StateDigest）。
- Durable/ACK 前缀与决策边界在 Dispatch Gate 每次 claim/commit 时重新校验；不会提前返回 Durable ACK，也不会减少必要 flush。

### 恢复与 Replay

1. R1 只读扫描前缀，验证 Header/Marker/CRC/序列与决策；
2. 从 Recovery Marker 的 Config/Anchor 重建隔离 `CoreLoop`；
3. 逐事件重放并与 Journal 记录的 `StepResult`/Digest 比对；
4. 全部一致才返回 `Complete`，否则报告失败并停止。

恢复仅面向内部状态重建；不构成生产外部对账授权。`RecoveryCertificate`、受信身份与生产发送权限属于 V1.0/R5 范围。

## OMS、Risk、Position、Funds

- **订单数量分区**：原始量 `Q`；正常已记账成交 `B`；经身份/来源/范围校验的累计回报下界 `R`；已知已发生但缺少明细的成交 `H = max(B,R) - B`；仍可能成交的 `P`；已被可靠终态证明不再成交而释放的 `L`；终态成交未知的 `V`；始终满足 `B + H + P + L + V = Q` 且各项非负。
- **撤回与终态**：撤回请求、撤单回报与终态证明分离；`Unknown` 撤单结果会停止新意图；重复/冲突成交按经济去重键处理，不覆盖原记录。
- **Risk**：以最坏净仓区间与总仓上界检查风险；未知暴露会 halt；风险拒绝在进入 Gate 前终止。
- **Funds**：每笔资源保留 order margin / position margin / charges；外部覆盖证据需要显式来源、版本与身份；本地预算检查与外部覆盖分开。
- **Position**：四桶持仓固定顺序；平仓预占按对应桶计算；`PositionAnchor` 为启动 fixture 基线，不支持运行时重载/快照恢复。

## Fail-Closed 交易发送门禁

`JournaledDispatchGate` 是持久化核心与外部交易端点之间的唯一发送门：

- **Durable/ACK 边界**：每次 claim/commit 检查 `acknowledged_sequence`、`durable_sequence` 与 `last_decision_boundary`；缺失一律拒绝。
- **Kill/Claim/Commit 线性化**：所有状态变更在单一 mutex 下；Kill 先于 claim 时中止未调用 permit；claim 后 Kill 使 commit 失败；已 commit 的外部调用保留 `unknown_after_commit`，不假装撤回、不自动重试。
- **证据与代际**：`RecoveryEpoch`、`LossGeneration`、`LatchVersion`、`EvidenceFence`、Worker/Journal 状态逐项校验；不匹配、fault、过期、重复、容量满均 fail-closed。
- **授权边界**：`enqueue_production` 永远返回 `ProductionCertificateUnavailable`；`Candidate`、FakeSource、布尔标志与模拟授权均不能打开生产 endpoint。`SimulationDispatchAuthorization` 仅接受 LocalSimulation 与 `p03.localsim.v1` profile/session。

## LocalSim 模拟交易闭环

- `LocalSimVenue` 实现模拟对手方：接收委托、部分/完全成交、撤单、重复成交去重、查询快照。
- `LocalSimJournaledRuntime` 把 `JournalCoordinator`、`JournaledDispatchGate`、`LocalSimVenue` 串成完整闭环：
  - 下单前经过 Journal Durable/ACK、Decision Durable、Gate 授权/claim/commit；
  - 成交和撤单回报再次经 Journal 持久化并驱动 CoreLoop 更新持仓/资金；
  - 支持正常 `shutdown()` 后 Journal Replay 验证。
- 全部授权与回报均为模拟语义，不包含真实网络、CTP、账户登录或实盘发送。

## 构建与运行

环境基线：Windows 11 x64、Visual Studio 2022 / MSVC、CMake ≥ 3.20（验证环境为 CMake 4.4.2、MSVC 19.44）。在 `project03/` 下执行：

```powershell
cd project03
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Debug：

```powershell
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

MSVC ASan（RelWithDebInfo）构建与运行方法见 `project03/docs/TESTING.md`。注意 Visual Studio 为多配置生成器，Release 可执行文件位于 `build\Release\`，Debug 位于 `build\Debug\`。

## Demo、Benchmark、Stress 与 Soak 使用方法

在 `project03/` 下：

```powershell
# 默认 LocalSim 闭环 Demo（含 Journal Replay 验证）
.\build\Release\p03_r4_localsim_demo.exe

# 分段 Benchmark：CoreLoop Step / Journaled Order / Gate / Flush 等
.\build\Release\p03_r4_localsim_demo.exe --bench

# 短时压力测试（512 cycles；连续双边报价、成交、撤单、去重、风险拒绝、生命周期切换）
.\build\Release\p03_r4_localsim_demo.exe --stress 512

# 受控持续运行：按窗口交替活跃/空闲，批次 Runtime 生命周期切换，逐批 Journal Replay 验证
.\build\Release\p03_r4_localsim_demo.exe --soak 1800

# 指定 Demo Journal 路径
.\build\Release\p03_r4_localsim_demo.exe --journal .\demo.journal
```

`--soak` 采用 20 cycles/批次、约 50ms/cycle 的节奏（每批约 40 笔接受委托），每 60 秒窗口内约 50 秒活跃 + 10 秒空闲；每批正常 `shutdown()` 后进行 Journal Replay 校验并清理临时 Journal。该模式用于受控持续运行与资源稳定性观察，不构成生产级长期 Soak。

## 最新可信性能基线

以下为本轮 V0.9 性能稳定性专项在**独立干净 Release 构建**下的可信基线（12 个独立进程轮次；轮次全部有效，未筛选最佳轮次）：

**环境**：Intel Core i7-14650HX（8 P-Core + 8 E-Core，16C/24T）、Windows 11 家庭中文版 10.0.26300、16 GB RAM、电源方案“平衡”、SSD（NTFS）、MSVC 19.44.35228.0、Release `/O2 /Ob2 /DNDEBUG`、无 CTP/网络；测量期间宿主后台负载约 8%–26%（前/后台常规应用存在）。

**C1 纯内存 CoreLoop（ReferenceMark，空状态，n=1,000,000，12 轮）**

| 指标 | 跨轮中位数 | 最小–最大 | 变异系数 (CV) |
|---|---:|---:|---:|
| P50 | 0.5µs | 0.5–0.5µs | 0%（输出 0.1µs 分辨率） |
| P95 | 0.6µs | 0.6–0.6µs | 0% |
| P99 | 0.7µs | 0.6–1.1µs | 19.6% |
| P99.9 | 1.7µs | 1.6–2.4µs | 12.6% |
| Max | 0.92ms | 0.23–3.53ms | 78.1%（OS 抢占离群值） |
| Throughput | 1,847,950/s | 1,798,570–1,898,350/s | 1.7% |

**C2 Journaled Order（SubmitOrder + WorkingReport；Journal/ACK/Gate/LocalSim；n=1024，12 轮）**

| 指标 | 跨轮中位数 | 最小–最大 | 变异系数 (CV) |
|---|---:|---:|---:|
| P50 | 1009.3µs | 992.4–1127.0µs | 3.5% |
| P95 | 1269.7µs | 1175.3–1926.4µs | 14.9% |
| P99 | 1692.9µs | 1349.7–2766.3µs | 21.3% |
| P99.9* | 15.19ms | 1.99–20.29ms | 48.8% |
| Max | 17.56ms | 8.97–23.59ms | 20.5% |
| Throughput | 883.5/s | 741.7–934.3/s | 5.8% |

\* n=1024 时 P99.9 仅由尾部极少数样本决定，仅作观测值，不作强结论。

**分段（12 轮中位数）**：`flush_total` P50 647.8µs（P99 956.3µs，Max 5.91ms，4 次/订单）；`write_total` P50 203.8µs；`journal_input` P50 492.9µs；`report_journal` P50 492.1µs；`venue_call` P50 5.9µs；Gate update/enqueue/claim/commit 均小于 1µs。进程 CPU 使用率约 105%–122%（主线程 + Journal Worker）。

**受控环境敏感性摘要**：

- P-Core（逻辑 CPU 4）绑定：CoreLoop P50 0.5µs、Journaled Order P50 936µs；E-Core（逻辑 CPU 18）绑定：CoreLoop P50 0.9µs、Journaled Order P50 1351µs（仅定位实验，不写入生产部署）。
- 4 / 12 / 24 路后台 CPU 忙循环：Journaled Order P50 约 1.13ms / 1.85ms / 18.3ms；24 路饱和时 Coordinator 等待回退路径受 Windows 定时器量化影响，尾延迟显著放大。
- 后台持续 `FlushFileBuffers` 磁盘负载：Journaled Order P50 约 1.50ms、P99 约 4.4ms、Max 约 65ms；CoreLoop P50 保持 0.5µs。
- 状态规模敏感性：空状态 ReferenceMark 0.5µs；63 笔在途订单状态约 48µs（Core Path 探针），每次 step 的动态分配随状态规模增长（空状态约 14 次，63 单/63 成交状态约 1149 次）。这是 V0.9 候选事务复制/校验设计的已知成本，受容量上限约束，不是回归。

**Stress 512（Release，3 轮独立运行）**：每轮 1024 accepted orders、512 risk rejections、512 duplicate fills、0 failures；耗时 2.98–3.07s；order P50 988.4–989.8µs、P99 1465.9–1611.2µs。复现历史约 3s / P99≈1.61ms 基线。

**30 分钟受控持续运行（`--soak 1800`，受控条件而非生产级长期 Soak）**：

| 观测项 | 结果 |
|---|---|
| 运行规模 | 30 个 60s 窗口（约 50s 活跃 + 10s 空闲）；1,144 个活跃批次 + 30 个空闲生命周期；22,880 cycles |
| 业务计数 | 45,760 accepted orders；22,880 risk rejections；22,880 duplicate fills；**0 failures** |
| Journal / Replay | 写入 201,315,606B；单文件最大 175,989B；1,174/1,174 生命周期正常 shutdown 后 Replay `Complete`、failure=0 |
| 队列 / Worker | 无 Worker/Coordinator 状态失败（1,174/1,174 检查通过）；队列高水位 1、max in-flight 1、waiting push/pop 0 |
| 延迟 / 吞吐（分窗口） | order P50 2.86–3.82ms（中位 3.67ms）；P99 5.53–11.64ms（中位 5.91ms）；accepted throughput 24.7–26.0/s；全样本 P50 3.59ms / P99 6.08ms / P999 20.18ms / Max 94.92ms |
| 资源 | 句柄恒为 52；私有内存 1,244KB → 2,344KB 后平台波动（峰值 2,396KB，含 Harness 保留样本）；工作集峰值 6,652KB；无空闲忙等（29/30 窗口 idle CPU 0ms） |
| 趋势说明 | 前 5 与后 5 窗口中位 P50 3.33→3.70ms、吞吐 26.0→25.3/s（−2.7%），与 CPU 有效频率/功率/热状态或核放置变化方向一致但未确认；Soak 后立即 `--bench` 恢复基线 0.5µs/0.992ms/0.639ms，无持续性系统缺陷证据 |

**历史基线与最新差异结论**：历史交付基线与本轮受控 Release 基线一致（CoreLoop P50 0.5µs、Journaled Order P50 ≈1.01ms、Flush P50 ≈0.65ms）。最新验收单次记录中的较慢数值未在相同源码/Release 配置下复现；根因分析、对照实验与剩余不确定性见 [PERFORMANCE_STABILITY_REPORT.md](project03/docs/PERFORMANCE_STABILITY_REPORT.md)。

## 性能测量条件及波动说明

- 性能受操作系统调度、P-Core/E-Core 放置、CPU 频率/电源状态、后台 CPU 与存储 I/O 竞争、Windows 定时器分辨率影响显著；所有报告均区分正常调度结果与受控实验条件。
- 本仓库不通过关闭安全防护、修改系统电源配置、设置实时优先级或生产路径 CPU affinity 来改善数字；不删除不利样本或历史数据。
- 尾延迟中的极端值（如 15–65ms）通常由 OS 抢占或 `FlushFileBuffers` 抖动主导；P99.9 在 1024 样本下统计支撑有限。
- CoreLoop 0.5µs 仅代表空状态纯内存 `ReferenceMark` 路径，不代表满容量状态或含 Journal 的交易延迟；Journaled Order 含 4 次真实 `FlushFileBuffers`，不代表真实交易所端到端延迟。

## 自动化测试与 GitHub Actions

- CTest 注册名来自 `tests/*_tests.cpp` 中实际 `TEST_CASE(...)` 声明；另含独立生命周期/Worker 失败 fail-stop 与跨进程崩溃探针。
- 当前基线（V0.9.2 补丁后）：Debug 771/771 PASS、Release 771/771 PASS、MSVC ASan 771/771 PASS；`/W4 /WX` 零编译告警；ASan 无标记。历史 V0.9 的 763/763 记录保留在对应报告与证据中。
- GitHub Actions 工作流位于 `.github/workflows/ci.yml`：在 `windows-2022`（VS 2022 基线）执行 Debug 配置/构建/CTest、Release 配置/构建/CTest，并运行 Release Demo；另含 `linux-tsan-gate` 专项作业，使用真实 ThreadSanitizer 对 `JournaledDispatchGate` 并发探针执行基线 red / 修复 green 验证（仅覆盖 Gate 最小源码集；完整 Windows-only 工程的 TSan 未验证）。
- 证据与命令：`project03/docs/TESTING.md`；精简机器可读验收证据见 [performance-stability-evidence.json](project03/docs/acceptance/2026-12-15-performance-stability-evidence.json)。

## 正式文档入口

| 文档 | 内容 |
|---|---|
| `project03/docs/ARCHITECTURE.md` | 分层架构、模块职责与设计原则 |
| `project03/docs/BUSINESS_INVARIANTS.md` | 业务不变量、数量分区、风控与资金契约 |
| `project03/docs/JOURNAL_AND_RECOVERY.md` | Journal 格式、Durable/ACK 与恢复/Replay 条件 |
| `project03/docs/RECONCILIATION.md` | 模拟外部证据与对账边界 |
| `project03/docs/DISPATCH_GATE.md` | Fail-Closed 门禁、Kill/Claim/Commit 与授权边界 |
| [PERFORMANCE.md](project03/docs/PERFORMANCE.md) | 历史与当前性能基线、测量口径与波动说明 |
| [PERFORMANCE_STABILITY_REPORT.md](project03/docs/PERFORMANCE_STABILITY_REPORT.md) | 本轮性能稳定性专项完整报告（根因、对照实验、持续运行） |
| [CONCURRENCY_HARDENING_REPORT.md](project03/docs/CONCURRENCY_HARDENING_REPORT.md) | V0.9.2 封板后并发正确性补丁报告（缺陷复现、契约、修复、专项测试、TSan 与性能影响） |
| [2026-12-16-concurrency-hardening-evidence.json](project03/docs/acceptance/2026-12-16-concurrency-hardening-evidence.json) | V0.9.2 并发正确性补丁精简机器可读验收证据 |
| `project03/docs/TESTING.md` | 构建配置、测试矩阵、ASan 与证据采集 |
| `project03/docs/LIMITATIONS.md` | 能力边界与剩余限制 |
| `project03/docs/DELIVERY_REPORT.md` | V0.9 交付结论与范围 |
| `project03/docs/ROADMAP.md` | V1.0 前置条件（真实 CTP、受信证书、Soak/SLA 等） |
| `project03/docs/adr/ADR001–ADR010.md` | 架构决策记录 |
| [performance-stability-evidence.json](project03/docs/acceptance/2026-12-15-performance-stability-evidence.json) | 本轮精简机器可读性能稳定性验收证据 |
| [2026-12-15-final-evidence.json](project03/docs/acceptance/2026-12-15-final-evidence.json) | 历史精简机器可读验收证据（保留） |
| `project03/docs/_archive/README.md` | 历史归档索引与恢复命令（归档分支） |

## 当前系统限制

- **未接入真实 CTP / 无实盘能力**：无 CTP SDK、无 `TraderAPI`/`MdAPI`、无真实账户登录/行情/报单/撤单；`SdkUnavailable` 保留。
- **无生产可信 `RecoveryCertificate` / 无真实外部对账**：生产 Dispatch Gate 永久关闭；`Candidate`、FakeSource 与布尔标志不能打开生产 endpoint；真实外部账户/订单/成交/持仓/资金对账未实现。
- **无物理掉电安全证明**：进程终止测试不等于掉电/撕裂写存储保证。
- **无完整工程 TSan / 生产级长期 Soak / 生产 SLA / 硬实时保证**：V0.9.2 已通过 Linux CI 对 `JournaledDispatchGate` 最小源码集执行真实 ThreadSanitizer（基线 red / 修复 green），但完整 Windows-only 工程（Win32 Journal File I/O 等）未在 TSan 下验证；30 分钟受控持续运行测试仅证明短中期受控稳定性，不等于生产级长期 Soak（60 分钟延长未执行）；Windows 非实时调度、定时器量化与存储 I/O 尾延迟不作硬实时承诺。
- **`EmergencyCancel` 特殊路径未实现**（ADR008）：撤单同样在 Gate 内处理，Kill 后阻断。
- **Gate/LocalSim 固定容量**：Gate 固定 64 槽；持续运行需按批次切换 Runtime/Journal 生命周期，不能无界累积。
- **CoreLoop 状态成本**：每步复制/校验全状态并按状态规模分配内存；63 单状态实测约 44–69µs/步、771–1,149 次分配/步（空状态 14 次），非零成本；上限受 `CapacityLimits` 约束。
- **等待回退与定时器量化**：Coordinator 等待采用 2ms yield + 1ms sleep 回退；高 CPU 过载时 `sleep_for(1ms)` 对齐 Windows ~15.6ms 定时器量化，会放大延迟；本轮未修改同步/持久化语义。
- **Benchmark 口径边界**：`--bench` 为同步闭环模型，无 open-loop 排队/coordinated omission 校正；P99.9 在 n=1024 下仅由 1–2 个尾部样本决定，只作观测；纯内存 0.5µs 仅代表空状态。
- **V0.9 不是生产实盘系统**；真实 CTP、受信身份、有效证书、真实对账、完整工程 TSan/掉电/Soak/SLA 属于 V1.0/R5 范围，详见 `project03/docs/ROADMAP.md`。
