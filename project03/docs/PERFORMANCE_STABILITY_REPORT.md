# V0.9 Performance Stability Report

日期：2026-12-15  
仓库：`git@github.com:wangwangscodeheart/HFT-Market-Making-Execution-Infrastructure.git`（项目代号：老三）  
基线提交：`2139bc2221158610f745fb0349d836c73d978927`（任务开始前 HEAD）  
范围：V0.9 正式封板前性能稳定性专项（Phase A–J）；不接入真实 CTP，不开启 V1.0。

---

## 0. 结论摘要

- **性能稳定性专项结论：PASS（受控 Release 条件）。** 在相同源码、独立干净 Release 构建、固定负载模型下，12 个独立进程轮次可重复历史交付基线的量级；30 分钟持续运行测试无非预期业务失败、无资源泄漏、无无界增长、无 Worker 失活或持续队列积压；测量条件、波动范围、根因与剩余不确定性均已记录。
- **V0.9 整体交付结论保持：CONDITIONAL PASS。** V0.9 仍是 LocalSim 模拟交易系统；真实 CTP、生产可信 `RecoveryCertificate`、真实外部对账、物理掉电安全、TSan、生产级长期 Soak 与生产 SLA 仍属于 V1.0/R5 范围。
- **历史基线与最新验收单次差异的根因：未确认代码性能回归。** 在干净隔离 Release 构建下，历史基线可复现（CoreLoop P50 0.5µs；Journaled Order P50 约 1.01ms；Flush P50 约 0.65ms）。最新验收记录中的较慢数值（CoreLoop P50 3.1µs、Journaled Order P50 4.9ms、Flush P50 1.9ms）在相同源码/配置下未复现；受控实验证明 P-Core/E-Core 调度、后台 CPU 负载、后台磁盘 I/O 与 Windows 定时器量化可造成同方向、可观的性能偏移。由于该验收记录缺少二进制哈希、精确命令行、进程隔离与后台负载记录，其**精确原因无法确认**，如实标记为未确认。
- **正式业务源码修改：无业务逻辑修改。** 仅新增一个只读诊断访问器 `LocalSimJournaledRuntime::coordinator_snapshot()`（暴露既有 Coordinator/Worker/Admission 只读快照），并在测试/诊断入口 `tests/r4_localsim_demo.cpp` 增加 `--soak` 持续运行模式；未修改 CoreLoop、OMS、Risk、Position、Funds、Journal 格式/写出/同步、Coordinator/Worker 等待语义、Dispatch Gate 安全条件或任何业务契约。既有 `--bench`、探针测量口径未修改。
- **全量回归：** Debug / Release / MSVC ASan 均 763/763 PASS（全新独立构建）；Release 专项 R2B4B 20/20、R4/GATE/LOCALSIM/DISPATCH 34/34、JOURNAL/CORE_REPLAY/R4-LocalSim 319/319 PASS；Demo Replay `Complete`；Stress 512 连续 3 轮 0 failures（2.98–3.07s，order P99 1.47–1.61ms）。
- **Git 提交 / CI：** 本轮变更提交并推送至 `main`（不 force push、不重写历史）；GitHub Actions `windows-2022` 工作流执行 Debug/Release CTest 与 Release Demo；最终提交 SHA 与 CI 状态见交付摘要。

---

## 1. 源码、构建与测量完整性

### 1.1 仓库确认

- 工作目录：`D:\HFT Market Making & Execution Infrastructure`（正确仓库，未操作其他仓库）。
- 分支：`main`，基线 HEAD：`2139bc2221158610f745fb0349d836c73d978927`，任务开始前工作区干净，remote 正确。
- 历史归档分支 `archive/pre-repository-cleanup-2026-12-15` 与 `cleanup/repository-governance-2026-12-15` 保留，未删除、未重写。
- 历史性能基线源码来源：`a181a3f`（R4 条目）与 `e1b2e37`（V0.9 加固）中 `journal_coordinator.cpp` 的等待优化与 `r4_localsim_demo.cpp` 的基准路径；此后至基线提交 `2139bc2` 业务/基准源码未变（仅文档/CI/归档治理）。

### 1.2 本轮源码变更审计

| 文件 | 变更性质 | 说明 |
|---|---|---|
| `project03/include/p03/local_sim_journaled_runtime.hpp` | 只读诊断 API | 新增 `CoordinatorSnapshot coordinator_snapshot() const` 声明；不改变状态、控制流或发送权限 |
| `project03/src/local_sim_journaled_runtime.cpp` | 只读诊断 API | 返回既有 `coordinator_.snapshot()`；无副作用 |
| `project03/tests/r4_localsim_demo.cpp` | 测试/诊断 Harness | 新增 `--soak <seconds>` 模式（有界批次生命周期、活跃/空闲切换、逐批 Journal Replay、进程资源采样）；`--bench` / `--stress` 行为不变 |
| `README.md` | 文档 | 根 README 中文化重写 |
| `project03/docs/PERFORMANCE.md`, `LIMITATIONS.md`, `DELIVERY_REPORT.md`, `TESTING.md` | 文档 | 保留历史数据/口径，追加本轮结果与限制 |
| `project03/docs/PERFORMANCE_STABILITY_REPORT.md` | 新文档 | 本专项报告 |
| `project03/docs/acceptance/2026-12-15-performance-stability-evidence.json` | 新证据 | 精简机器可读测试/性能证据 |

未修改的正式源码：`core.*`、`oms.*`、`risk.*`、`funds.*`、`positions.*`、`ledger.*`、`journal_*`、`journaled_dispatch_gate.*`、`local_sim.*`、`core_replay.*`、`r3*`、`business_journal_codec.*`。未修改 Benchmark 测量口径、历史数据或既有验收 JSON。

### 1.3 独立 Release 构建与验证

- 构建目录：`%TEMP%\p03_v09_stab_release`（仓库外，全新 configure/build）。
- 生成器：Visual Studio 17 2022，x64；`--config Release`。
- 编译器：MSVC 19.44.35228.0（工具集 14.44.35207）。
- 验证到的 Release 编译参数：`/O2 /Ob2 /DNDEBUG`（CMake `CMAKE_CXX_FLAGS_RELEASE`），无 ASan/`P03_SANITIZE`。
- 目标编译参数：`/W4 /WX /permissive- /utf-8 /EHsc`；构建无 C/C++ 编译告警；仅 MSBuild 因输出目录位于 `%TEMP%` 产生 `MSB8029` 提示（与编译配置/代码无关）。
- 测量二进制：`%TEMP%\p03_v09_stab_release\Release\p03_r4_localsim_demo.exe`
  - 测量时 SHA256：`c156f5c76be53f5475932ed3bc14319634f63ed8245c71c0f29beae3e0a0441e`
- 所有正式性能测量均在独立时间窗口顺序执行；测量期间未运行编译、全量 CTest 或 ASan；并记录宿主 CPU 负载与进程 CPU/内存/句柄。

---

## 2. Phase A：Benchmark 测量可信度审查

### 2.1 审查范围

完整读取并核验：

- `project03/tests/r4_localsim_demo.cpp`（Demo / `--bench` / `--stress` / 本轮新增 `--soak`）
- `project03/diagnostics/core_step_benchmark.cpp`
- `project03/diagnostics/core_state_benchmark.cpp`
- `project03/diagnostics/core_path_benchmark.cpp`
- `project03/diagnostics/core_attribution_probe.cpp`
- `project03/diagnostics/core_allocation_probe.cpp` + `allocation_meter.*` + `allocation_meter_selftest.cpp`
- `project03/diagnostics/queue_signal_runtime_probe.cpp`
- `project03/scripts/capture-*.ps1` 与 `check-*.cjs`（采集/验证口径）
- 计时与百分位实现、相关调用路径（`LocalSimJournaledRuntime`、`JournalCoordinator`、`JournalWorker`、`JournalWriter`、`JournalFile`、`JournaledDispatchGate`、`LocalSimVenue`、`CoreLoop`）。

### 2.2 逐个 Harness 审查结论

| Harness | 模型/规模 | 预热 | 计时/百分位 | 状态与污染 | 主要边界/风险 |
|---|---|---|---|---|---|
| R4 Demo `--bench` CoreLoop | 空状态 ReferenceMark；n=1,000,000；单线程 | 1000 steps | 每 step 两次 `steady_clock::now()`；`stats` 使用 `index=min(n-1, p*n)`；输出 0.1µs 四舍五入 | 每轮新 `CoreLoop`；状态恒定（0 订单），无累积 | 空状态不代表大状态；计时器调用与 `push_back` 在吞吐分母内；P99.9 由百万样本支撑 |
| R4 Demo `--bench` Journaled Order | n=1024；每批 64；SubmitOrder + WorkingReport（Journal/ACK/Gate/LocalSim） | 4 笔预热（单 Runtime） | Runtime 内部 `steady_clock` 分段；`TimingIo` 原子累计 write/flush；`journal_elapsed` 含 16 个批次的 Runtime 建停、临时文件创建/删除 | 每批新建 Runtime/Journal 并在结束后删除；Gate 固定容量内；无跨批状态污染 | 吞吐含批次生命周期与删除开销；`stats` 同上；4 次真实 Flush/订单；批次首单有冷启动成分；未见 Debug/Release 混淆 |
| R4 Demo `--stress N` | N cycles；20 cycles/批；双边报价/成交/撤单/去重/风险拒绝 | 每 Runtime 建立与参考价 | 直接 `steady_clock` 包裹各操作；`stats` 同上 | 每批新 Runtime/Journal；取消 action 每批本地序列；不超过 Gate 60/64 槽 | 短时压力，不观测长期资源/窗口趋势，不验证 Replay；不能当 Soak |
| `core_step_benchmark` | 标准 6 事件 fixture；warmup 50 + 500 cycles；每 cycle 新建 CoreLoop | 50 cycles | 仅计 `core.step`；外部 `invariant`/`canonical_state` 不计时；独立测量 timer overhead；nearest-rank | 每 cycle 新 CoreLoop；固定输入；无累积 | 每 stage n=500，只报 P50/P99；非稳态大规模 |
| `core_state_benchmark` | working/filled × 0/8/32/63 订单；每 profile warmup 20 + 100 | 20/profile | 计时 step；外部 invariant/尺寸校验不计时；P50=index49 (100样本，等价 50th)，P99=index98 (99th) | 每 profile 独立 CoreLoop；状态固定 | 样本量小；不报 P99.9；不含 setup |
| `core_path_benchmark` | 9 操作 × 4 背景规模 + filled ReferenceMark；共 40 profiles；默认 warmup20/samples200 | 20/profile | 每次新 fixture 的 closed-loop 单步计时；nearest-rank；明确 `p999_supported=false`；外部 oracle/invariant 不计时 | 每次迭代重建 fixture；无跨轮污染 | 单步冷 fixture 模型，不含持续吞吐/队列；p999 不支持 |
| `core_attribution_probe` | 状态复制/不变式/风控/账本/OMS 组件代理 + whole-step 控制组；默认 warmup20/samples500（本轮 5/50） | 5/profile（本轮） | 组件代理与 whole-step 标定；明确“数值不可相加”；nearest-rank | 每个 sample 独立 fixture/setup | 代理值不能相加；仅作根因定位；p999 不支持 |
| `core_allocation_probe` | 4 操作 × 4 背景规模 + filled ReferenceMark；warmup5/samples20 | 5/profile | 仅统计当前线程可替换 C++ `new/delete`（`allocation_meter`）；计 whole step，不含 setup/断言/输出；控制组验证 scope 不改变结果 | 每次重建 fixture；`stable_within_profile` 校验 | 不含 malloc 直调/RSS/峰值；不是泄漏平衡 |
| `queue_signal_runtime_probe` | BoundedQueue 1p1c/2p1c/full/timeout/close、WorkSignal、LocalSimulator Runtime 直接操作 | N/A | 直接操作计时；nearest-rank；不声称数值可相加 | 每场景独立队列/运行时；关闭并校验 drain/FIFO | timeout 场景反映 Windows 计时器量化（约 15.6–16.5ms）；不能代表 Journal 整链路 |

### 2.3 十项可信度检查结论

1. **历史与当前源码/配置/输入/规模**：基准路径（`--bench` CoreLoop 与 Journaled Order）历史与当前一致；`journal_coordinator.cpp` 等待机制自 `a181a3f` 未变；`core.cpp` 自初始归档未变。输入夹具、批次大小、样本数与状态规模一致。历史优化后日志 `evidence-local/r4/20261214_release/demo_bench_release_v09_optimized.log` 与本轮干净 Release 量级一致。
2. **Debug/Release 混淆**：CMake 使用 VS 多配置生成器；必须显式 `--config Release`。历史交付时仓库内 `project03/build` 实际仅保留 Debug 配置（无 `build/Release`），若直接按旧路径运行可能误用 Debug/缺失文件；本轮使用独立干净 Release 构建并验证参数。验收 JSON 未记录测量二进制路径/哈希，属于其证据缺口（本轮已补齐）。说明：现有 Debug 二进制实测 CoreLoop P50 约 12.6µs、Journaled P50 约 2.37ms，与验收记录的 3.1µs/4.9ms 不同，因此验收记录**不是单纯由 Debug 构建造成**。
3. **编译器优化**：Release `/O2 /Ob2 /DNDEBUG` 已验证；无 sanitizer/调试选项；`/W4 /WX` 零告警。
4. **预热**：CoreLoop 1000 steps；Journaled 4 笔预热且每批 64 单；探针预热明确。批次 Runtime 首单冷启动属于测量模型的一部分，与历史一致；不人为调整口径。
5. **计时器开销与精度**：`std::chrono::steady_clock` 在本机 QPC 频率 10,000,000Hz（100ns 计数单位）；`core_step_benchmark` timer overhead 中位 0ns、P99 100ns（按 100ns 分辨率显示）；`--bench` CoreLoop 每步两次 `now()` 开销包含在样本内且未扣除，吞吐分母亦包含该开销及统计数组写入；该口径历史一致，未修改。
6. **计时区间内非必要工作**：`--bench` CoreLoop 的 `push_back` 在计时区间外，但吞吐总时长包含之；Journaled Order 的 `result.timing` 分段使用 `steady_clock` 包装且 `TimingIo` 原子累计在 OS 调用之后，存在极小仪器开销；未在计时区间做日志/格式化/排序（排序在样本收集后）。探针的外部校验/断言在计时区间外。
7. **百分位计算**：R4 Demo `stats` 使用 `index = clamp(floor(p*n), 0, n-1)`，比标准 nearest-rank `ceil(p*n)-1` 偏高至多 1 个秩位（例如 n=1024、p=0.5 取索引 512 而非 511）；对 n=1,000,000 可忽略，对 n=1024 仅一秩差，且历史口径一致，**不修改测量口径以制造更优结果**。诊断探针使用标准 nearest-rank；`core_state_benchmark` 的 100 样本索引 49/98 等价 50th/99th。`P99.9` 在 n=1024 时仅由约 1–2 个尾部样本决定，只作观测、不作强结论。
8. **Coordinated omission / 负载模型**：所有基准与 Stress/Soak 均为顺序、同步、闭环模型（等待 ACK/Durable 后再发下一事件），不存在 open-loop 到达压力与排队，因此不包含 coordinated omission 校正，也不能外推为交易所端到端或开放环吞吐。基准与压力模型已明确区分，未宣称 SLA。
9. **状态累积/跨轮污染**：CoreLoop 基准状态为空且不变；Journaled Order 每 64 单重建 Runtime/Journal；探针每 sample 独立夹具；Stress/Soak 每 20 cycles 重建 Runtime（Gate 固定 64 槽，单批最多使用 60 槽）；测试后清理临时 Journal；未发现跨轮状态污染或对象无限增长。
10. **测量期间混入其他任务**：本轮所有正式基准在独立顺序窗口执行；未并行编译/全量 CTest/ASan；记录了宿主 CPU 负载（8%–26% 常规后台应用）。历史验收 JSON 未记录隔离/后台状态，属于其测量条件不确定性。

---

## 3. Phase B：受控性能测试环境

| 项目 | 实测/采集结果 | 备注 |
|---|---|---|
| CPU | Intel Core i7-14650HX，Family 6 Model 183 Stepping 1 | 16 物理核 / 24 逻辑处理器 |
| 拓扑 / P-E | Windows CPU Set：lp0–15 EfficiencyClass=1（8 P-Core ×2 SMT），lp16–23 EfficiencyClass=0（8 E-Core） | 由 `GetSystemCpuSetInformation` 实测 |
| 频率/温度 | WMI `MaxClockSpeed/CurrentClockSpeed=2200MHz`（静态/平台报告值）；性能计数器采样 `Processor Frequency=1970MHz`、`% Processor Performance≈188.98%`（测试后轻载采样，不能代表负载中逐秒频率）；`Thermal Zone Information` 采样 301K（≈27.9°C，非 CPU die 温度）；WMI `MSAcpi_ThermalZoneTemperature` 未返回 | 逐核动态频率/CPU die 温度/降频原因未获取，未虚构；负载中频率变化仅作为未确认因素 |
| Hypervisor | `HypervisorPresent=True` | 环境包含虚拟化/内核隔离特性 |
| 操作系统 | Microsoft Windows 11 家庭版中文版 10.0.26300 | |
| 电源方案 | `381b4222-...` 平衡（SCHEME_BALANCED），PROCTHROTTLEMIN=5%，MAX=100% | 未修改系统电源配置 |
| 内存 | 总物理 ~16.87GB（OS 可见 16,478,072KB）；测试前可用 ~4.1–4.6GB | |
| 存储 | UMIS RPJYJ1T24RLS1QWY SSD；C: NTFS；Journal 位于系统临时目录（同 SSD/卷） | 未写满/未清理系统盘 |
| MSVC / CMake | MSVC 19.44.35228.0（14.44.35207）；CMake 4.4.2；VS 17 2022 | Release `/O2 /Ob2 /DNDEBUG` |
| 计时器 | QPC 频率 10,000,000Hz；`NtQueryTimerResolution` 返回 min=156250、max=5000、current=10000（100ns 单位）；`queue_signal_runtime_probe` 中 1ms CV 超时实测 P50≈15.79ms | 反映有效等待/定时器量化行为 |
| 进程优先级/亲和性 | 默认 Normal；默认 affinity mask `0xFFFFFF`（24 逻辑 CPU）；基准/Soak 未设置 CPU 亲和性 | 亲和性仅用于定位实验 |
| 后台负载 | 常规后台应用存在（IDE/浏览器/聊天/同步/VPN 等）；基准窗口宿主 CPU 8%–26%；系统级上下文切换约 4.2万–7.3万/s、页错误约 5.4k–8.7k/s（短采样） | 未关闭安全防护/未改系统设置 |
| 不可获取项 | CPU die 温度/逐核动态频率/降频原因、硬件性能计数器（cycles/instructions/IPC/cache misses）、单进程上下文切换/线程迁移精确计数 | 明确记录为未采集，不作推断 |
| 测量进程 CPU/句柄/内存 | 通过 Win32 `GetProcessTimes` / `GetProcessHandleCount` / `K32GetProcessMemoryInfo` 获取（12 轮与 Soak） | 见第 4/5 节 |

---

## 4. Phase C：重复测量与性能稳定性分析

### 4.1 C1/C2 跨轮统计（12 轮独立 Release 进程）

每个进程执行一次完整 `--bench`（1,000,000 次空状态 `CoreLoop` ReferenceMark + 1024 个 Journaled Order）。12 轮全部有效，未筛选最佳轮次。

#### C1 纯内存 CoreLoop（n=1,000,000 / 轮）

| 指标 | 跨轮中位数 | 最小 | 最大 | IQR | CV |
|---|---:|---:|---:|---:|---:|
| P50 | 0.5µs | 0.5µs | 0.5µs | 0.0µs | 0%（0.1µs 输出分辨率） |
| P95 | 0.6µs | 0.6µs | 0.6µs | 0.0µs | 0% |
| P99 | 0.7µs | 0.6µs | 1.1µs | 0.1µs | 19.6% |
| P99.9 | 1.7µs | 1.6µs | 2.4µs | 0.2µs | 12.6% |
| Max | 919.4µs | 230.7µs | 3533.5µs | 561.7µs | 78.1% |
| Throughput | 1,847,950/s | 1,798,570/s | 1,898,350/s | 43,130/s | 1.7% |

#### C2 Journaled Order（n=1024 / 轮；SubmitOrder + WorkingReport）

| 指标 | 跨轮中位数 | 最小 | 最大 | IQR | CV |
|---|---:|---:|---:|---:|---:|
| P50 | 1009.3µs | 992.4µs | 1127.0µs | 11.2µs | 3.5% |
| P95 | 1269.7µs | 1175.3µs | 1926.4µs | 71.1µs | 14.9% |
| P99 | 1692.9µs | 1349.7µs | 2766.3µs | 313.7µs | 21.3% |
| P99.9* | 15.19ms | 1.99ms | 20.29ms | 10.10ms | 48.8% |
| Max | 17.56ms | 8.97ms | 23.59ms | 4.40ms | 20.5% |
| Throughput | 883.5/s | 741.7/s | 934.3/s | 48.6/s | 5.8% |

\* P99.9 在 n=1024 下仅由约 1–2 个尾部样本决定；仅记录，不作强结论。

#### 分段与资源（12 轮中位数）

| 分段/指标 | 中位数 | 说明 |
|---|---:|---|
| `journal_input` P50 | 492.9µs | SubmitOrder 事件的 Journal Input/Decision/ACK/Gate 前段 |
| `report_journal` P50 | 492.1µs | WorkingReport 事件的 Journal 往返 |
| `flush_total` P50 | 647.8µs | 4 次真实 `FlushFileBuffers` / 订单；P99 956.3µs，Max 5.91ms |
| `write_total` P50 | 203.8µs | Journal 文件写入 |
| `venue_call` P50 | 5.9µs | LocalSim 同步处理 |
| Gate update/claim/commit P50 | <1µs | 单 mutex 固定槽 |
| 进程 CPU | 105%–122% | 主线程 + Journal Worker 并行；每轮 wall 1.71–1.99s |
| 进程峰值工作集/句柄 | 见原始日志 `rounds.json`；运行期稳定（约 5–6MB / 50 左右） | 单次短进程 |

#### 12 轮逐轮数据（可追溯；全部有效轮次）

| 轮 | Core P50µs | Core P99µs | Core P99.9µs | Core Maxµs | Core 吞吐/s | Journal P50µs | Journal P95µs | Journal P99µs | Journal Maxµs | Journal 吞吐/s | Flush P50µs | Flush P99µs |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 0.5 | 0.8 | 1.7 | 230.7 | 1,898,000 | 1000.2 | 1175.3 | 1349.7 | 15515 | 928.4 | 642.1 | 844.0 |
| 2 | 0.5 | 0.6 | 1.7 | 388.6 | 1,898,350 | 1013.6 | 1252.5 | 1682.9 | 18792 | 882.7 | 648.4 | 897.2 |
| 3 | 0.5 | 0.8 | 1.6 | 925.0 | 1,818,500 | 992.4 | 1200.4 | 1436.7 | 17558 | 934.3 | 640.9 | 822.5 |
| 4 | 0.5 | 0.6 | 1.9 | 645.3 | 1,882,180 | 1004.9 | 1268.6 | 1692.9 | 16398 | 898.9 | 650.1 | 927.4 |
| 5 | 0.5 | 0.6 | 1.9 | 1140.0 | 1,847,950 | 1001.0 | 1235.3 | 1419.6 | 23588 | 902.7 | 647.6 | 837.4 |
| 6 | 0.5 | 0.7 | 1.7 | 1664.4 | 1,859,270 | 1011.2 | 1269.7 | 1702.5 | 20091 | 868.3 | 648.8 | 1026.3 |
| 7 | 0.5 | 1.1 | 1.7 | 1989.8 | 1,798,570 | 1127.0 | 1926.4 | 2766.3 | 19440 | 741.7 | 692.6 | 1341.3 |
| 8 | 0.5 | 0.7 | 1.7 | 1161.5 | 1,841,730 | 1010.1 | 1274.8 | 1591.9 | 8969 | 921.5 | 646.6 | 961.6 |
| 9 | 0.5 | 0.7 | 2.0 | 677.8 | 1,856,290 | 1014.6 | 1311.3 | 1881.9 | 20934 | 854.1 | 649.3 | 1076.0 |
| 10 | 0.5 | 0.7 | 2.0 | 919.4 | 1,835,810 | 1012.2 | 1290.8 | 1750.4 | 15691 | 893.5 | 647.8 | 1052.0 |
| 11 | 0.5 | 0.6 | 2.4 | 3533.5 | 1,829,130 | 1009.3 | 1319.8 | 2025.0 | 20223 | 852.3 | 649.3 | 1069.5 |
| 12 | 0.5 | 0.7 | 1.6 | 599.8 | 1,872,260 | 1003.5 | 1306.4 | 1710.8 | 17453 | 883.5 | 646.0 | 956.3 |

说明：第 7 轮宿主负载相对较高（host CPU 25.5%），Journal P50/P99 同步升高；这与后文受控后台负载实验方向一致，但所有轮次均保留。

#### 诊断探针补充结果（Release）

- `core_step_benchmark`：6 事件 fixture 单步 P50 0.6–2.2µs（ReferenceMark 0.6µs、SubmitOrder 1.6µs、WorkingReport 1.2µs、聚合成交 1.5–2.2µs）；timer overhead P50 0ns / P99 100ns。
- `core_state_benchmark`：空状态 0.7–0.8µs；working 8/32/63 单 P50 5.8/22.8/43.6µs；filled 8/32/63 单 P50 8.8/28.8/69.0µs。
- `core_path_benchmark`（200 samples/profile）：background 0 → 63 单时 ReferenceMark P50 0.8µs → 50.0µs，SubmitOrder 1.5µs → 56.8µs，UniqueTrade 1.4µs → 50.7µs，Cancel/Invalid/RiskReject 均随状态规模线性上升；所有 oracle/invariant/canonical 检查通过。
- `core_attribution_probe`：63 单 filled 时 state_copy P50 20.1µs、invariant P50 25.5µs、canonical_state P50 397.7µs（控制组；canonical 不用于正常 step 提交路径但用于 P03_TESTING checkpoint/诊断）；组件值不可相加。
- `core_allocation_probe`：空状态 ReferenceMark 14 次分配/1712B，63 单 unfilled 771 次/81,344B，63 单 filled 1149 次/117,024B；SubmitOrder 63 单 unfilled 855 次/91,936B；所有 profile 稳定且 control 结果一致。
- `queue_signal_runtime_probe`：BoundedQueue 1p1c enqueue/dequeue P50 100ns，residence P50 6.9µs/P99 52.4µs；2p1c residence P50 15.7µs/P99 121.3µs；`pop_until`/`push_until` 1ms 超时实测 P50 ≈15.79ms/15.66ms（Windows 定时器量化）；LocalSimulator Runtime 直接 submit_step P50 17.8µs/P99 45µs（不含 Journal）。

### 4.2 C3 受控调度/负载对照实验

所有实验均在独立 Release 进程顺序执行；每组 3–5 个有效轮次；中位数如下（原始输出保留于本地 `evidence-local/perf-stability-20261215/`，精简汇总见机器可读证据 JSON）。

| 条件 | 轮次 | Core P50（µs） | Core P99（µs） | Journal P50（µs） | Journal P99（µs） | Journal 吞吐/s | Flush P50（µs） | 结论 |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| 默认调度（12 轮基准） | 12 | 0.5 | 0.7 | 1009.3 | 1692.9 | 883.5 | 647.8 | 正常基准 |
| P-Core affinity（lp4，EfficiencyClass=1） | 5 | 0.50 | 1.00 | 936.0 | 1865.4 | 928.3 | 593.2 | P-Core 更快；仅定位 |
| E-Core affinity（lp18，EfficiencyClass=0） | 5 | 0.90 | 1.00 | 1350.6 | 3420.1 | 640.0 | 744.9 | E-Core 明显较慢；仅定位 |
| 后台 4 路 CPU 忙循环 | 3 | 0.60 | 0.70 | 1132.5 | 1820.6 | 759.1 | 682.5 | 轻度竞争上升 |
| 后台 12 路 CPU 忙循环 | 3 | 0.70 | 1.50 | 1852.8 | 2635.8 | 506.5 | 945.9 | 中度竞争约 1.8× |
| 后台 24 路 CPU 忙循环（逻辑核饱和） | 2 | 1.50 | 1.90 | 18327.4 | 34480.5 | 50.1 | 847.2 | Coordinator 等待回退命中定时器量化，尾/中位显著放大 |
| 后台持续 WriteThrough+Flush 磁盘负载 | 3 | 0.50 | 0.70 | 1498.1 | 4417.4 | 519.2 | 1038.2 | CPU 核心几乎不变；flush 与 Journal 尾延迟放大（P99.9≈63.8ms，Max≈65ms） |

- **冷启动与预热**：第 1 轮（干净启动）与后续轮次无系统性差异（Core P50 0.5µs；Journal P50 1000µs vs 中位 1009µs），未见需额外预热的持续升温效应；批次内首单冷启动已由“每批新建 Runtime”模型保留。
- **正常调度结论**：在正常 Windows 平衡电源/默认调度下，12 轮基线稳定；P/E 放置与后台负载会造成可预测的倍数级偏移，但不会改变业务正确性，也不构成代码回归。生产架构**不写入 CPU affinity**。

### 4.3 性能异常的根因证据链（摘要，详见第 6 节）

```text
异常指标（最新验收 P50 3.1µs / 4.9ms / Flush 1.9ms，历史 0.5µs / 1.01ms / 0.65ms）
  → 可复现条件：干净独立 Release（相同源码/配置/输入）12 轮不可复现验收慢值；复现历史基线
  → 分段测量：Journaled Order ≈ input 493µs + report 492µs；flush_total P50 648µs（4 次真实 flush）
  → 具体调用路径：submit_order → coordinator（Input durable/ACK → CoreLoop step → Decision durable/ACK）
      → gate → LocalSim → report 回报再走同一 Journal 路径
  → 根因假设：验收单次记录缺少隔离/二进制哈希；可能受外部 CPU 竞争/磁盘 I/O/P-E 调度/电源状态影响
  → 对照实验：P/E affinity、4/12/24 路 CPU 负载、后台磁盘 Flush 负载、timer 量化均复现同方向放大
  → 根因确认/剩余不确定性：排除“源码性能回归”（高置信）；精确的验收测量环境原因因证据缺失未确认
```

---

## 5. Phase D：30 分钟持续运行与资源稳定性

### 5.1 测试方法与范围

- 命令：`p03_r4_localsim_demo.exe --soak 1800`（最终 Release 构建）。
- 模型：30 个 60s 窗口；每窗口约 50s 活跃（20 cycles/Runtime 批次、每 cycle 约 50ms 目标节奏、新 Runtime/新 Journal、正常 shutdown、逐批 Replay 校验并清理临时 Journal）+ 约 10s 空闲（保持一个 Runtime 打开、仅 ReferenceMark，无主动交易，检测 Worker 空闲空转）。
- 持续运行负载：22,880 cycles；45,760 accepted orders；22,880 risk rejections；22,880 duplicate fills；1,144 活跃批次 + 30 空闲生命周期（1,174 次 Runtime 生命周期与 Journal Replay 验证）。
- 明确边界：这是约 30 分钟的受控持续运行测试，**不是**生产级长期 Soak；条件允许时原计划可延长至 60 分钟，本轮未延长（墙钟预算），不宣称长期验证。

### 5.2 业务正确性与故障安全

| 观测项 | 结果 |
|---|---|
| Accepted Orders | 45,760 |
| Risk Rejections | 22,880（每 cycle 指定的越界价格委托均被拒绝且未调用发送） |
| Duplicate Fills | 22,880（重复 trade_id 均返回 `Error::Duplicate`，无额外成交/持仓） |
| Unexpected Failures | **0** |
| Gate | 每批 `open=true, kill=false, total=returned=60, aborted=0, unknown=0`；无 Permit 重放/异常放行 |
| Worker/Coordinator 状态检查 | 1,174/1,174 PASS（活跃前 Running/Ready；关闭后 Stopped/Joined、无 fault） |
| 队列高水位 | admission queue `high_water` 最大 1；采样时 pending batches 最大 0；Worker `max_in_flight` 最大 1；waiting push/pop 最大 0 |
| ACK/Queue 停滞 | 无长时间停滞；每 cycle 同步完成 Input/Durable/ACK/Decision Durable/ACK |
| Journal Replay | 1,174/1,174 `ReplayStatus::Complete`，`ReplayFailure::None`；失败 0；活跃批次 Replay 校验计 40 orders / 40 trades / position 40（与 20 cycles 业务模型一致）；总 Replay 耗时 45.1s |
| 正常退出/清理 | 退出码 0；`cleanup_ok=1`；临时 Journal 目录清理完成 |

### 5.3 分窗口延迟、吞吐与趋势

| 窗口 | cycles | accepted | failures | journal bytes | order P50µs | order P99µs | order Maxµs | accepted/s | process CPU% | host CPU% | WS KB | Private KB | handles | idle ms |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 780 | 1560 | 0 | 6,855,360 | 3384 | 5772 | 19929 | 26.0 | 30.3 | 9.3 | 5296 | 1244 | 52 | 0.00 |
| 5 | 740 | 1480 | 0 | 6,508,782 | 3330 | 11639 | 63582 | 24.7 | 30.4 | 11.1 | 5648 | 1580 | 52 | 0.00 |
| 10 | 760 | 1520 | 0 | 6,684,651 | 3427 | 6349 | 79767 | 25.3 | 30.8 | 11.3 | 6076 | 2024 | 52 | 0.00 |
| 15 | 760 | 1520 | 0 | 6,689,211 | 3625 | 5862 | 20008 | 25.3 | 31.3 | 7.0 | 6048 | 1892 | 52 | 0.00 |
| 20 | 760 | 1520 | 0 | 6,689,211 | 3754 | 6005 | 20873 | 25.3 | 34.5 | 7.0 | 6148 | 2208 | 52 | 0.00 |
| 25 | 760 | 1520 | 0 | 6,689,211 | 3442 | 5876 | 94917 | 25.3 | 31.9 | 9.2 | 6184 | 2208 | 52 | 0.00 |
| 30 | 760 | 1520 | 0 | 6,689,211 | 3703 | 5793 | 23732 | 25.6 | 33.7 | 7.5 | 6320 | 2344 | 52 | 0.00 |

（全部 30 窗口原始行与解析数据见本地 `evidence-local/perf-stability-20261215/soak/`；汇总与趋势见下表。）

- 全运行 45,760 个订单样本：P50 3,587.2µs、P95 5,288.2µs、P99 6,076.4µs、P99.9 20,184.2µs、Max 94,916.7µs；平均 accepted throughput 25.42/s。
- 跨窗口：P50 2,864–3,822µs（中位 3,667µs）；P99 5,526–11,639µs（中位 5,907µs）；吞吐 24.7–26.0/s。第 5 窗口 P99/Max 出现 11.6ms/63.6ms 离群，未伴随业务/Worker/Replay 失败。
- 前后趋势：前 5 窗口 P50/P99/吞吐中位为 3,330µs / 5,772µs / 26.0/s；后 5 窗口为 3,698µs / 5,931µs / 25.3/s（P50 +11%，吞吐 −2.7%，进程 CPU 30.3%→33.9%）。该小幅漂移与 30 分钟内 CPU 有效频率/功率/热状态或核放置变化方向一致（CPU 时间同步上升而宿主 CPU 负载下降），但负载中的逐核频率/温度未采集，**精确原因未确认**；同时不存在内存/句柄/队列/Worker/Replay/业务退化，且 Soak 后立即运行 Release `--bench` 恢复基线（Core P50 0.5µs；Journal P50 992.3µs；Flush P50 638.5µs），不支持持续性系统缺陷。
- 与 `--bench` 延迟差异说明：Soak 是低占空周期负载（`sleep_until` 50ms 目标受 Windows 定时器量化影响，实测约 15.5 cycles/s，周期约 64ms）且每批新建 Runtime/Journal 并 Replay，进程在周期之间休眠，易受 P/E 调度、CPU 低频状态与后台负载影响；`--bench` 为连续背靠背测量模型。两者不直接等同，Soak 的 3.6ms 级 P50 不代表 `--bench`/最大持续吞吐路径回归。

### 5.4 资源稳定性

| 资源 | 观测结果 | 判定 |
|---|---|---|
| 进程句柄 | 全部 30 窗口恒为 52；峰值 52，结束 52 | 无句柄泄漏/增长 |
| 私有内存 | 第 1 窗口 1,244KB → 末窗口 2,344KB；峰值 2,396KB；早期上升后平台波动（1,892–2,396KB） | 预期增长：Soak Harness 保留全部 45,760 个延迟样本（约 0.4MB 向量）及分配器状态；无持续单调增长，判定无泄漏 |
| 工作集 | 5,296KB → 6,320KB；峰值 6,652KB | 有界波动，无持续增长 |
| 空闲 CPU | 29/30 窗口 `idle_cpu_ms=0`；1 个窗口为 15.625ms（约 10s 内一个 OS 定时 tick） | 无 Worker 空转/忙等待 |
| Journal 文件 | 每活跃窗口约 6.5–6.9MB；单文件最大 175,989B；总写入 201,315,606B；逐批 Replay 后删除 | 与活跃事件量线性、单文件有界；无无界文件/磁盘增长 |
| 队列 | high-water 1；max in-flight 1；waiting push/pop 0；采样 pending 0 | 无积压/无界队列 |
| 死锁/活锁/失活 | 1,174 次生命周期全部正常退出/Join/Replay；0 failure | 未发现死锁、活锁、Worker 失活或 ACK 停滞 |

结论：30 分钟受控持续运行**通过**业务正确性与资源稳定性验收；无泄漏、无无界增长、无积压、无 Worker/Replay 失败。

---

## 6. Phase E：根因定位详情

### 6.1 历史基线与最新验收差异

| 指标 | 历史交付基线 | 最新验收单次记录 | 本轮 12 轮中位数 | 本轮范围 | 结论 |
|---|---:|---:|---:|---:|---|
| CoreLoop P50 | 0.5µs | 3.1µs | 0.5µs | 0.5–0.5µs | 历史复现 |
| CoreLoop P99 | 0.7µs | 3.7µs | 0.7µs | 0.6–1.1µs | 历史复现 |
| CoreLoop P99.9 | 1.6µs | 135.3µs | 1.7µs | 1.6–2.4µs | 历史复现 |
| CoreLoop Max | 未确认 | 21.58ms | 0.92ms | 0.23–3.53ms | OS 抢占离群值 |
| CoreLoop 吞吐 | 1,790,000/s | 245,458/s | 1,847,950/s | 1.80–1.90M/s | 历史复现 |
| Journaled Order P50 | 1.01ms | 4.9128ms | 1.009ms | 0.992–1.127ms | 历史复现 |
| Journaled Order P99 | 1.56ms | 12.0913ms | 1.693ms | 1.35–2.77ms | 历史量级内 |
| Journaled Order 吞吐 | 934/s | 187.033/s | 883.5/s | 741.7–934.3/s | 历史量级内 |
| Flush 总 P50 | 0.65ms | 1.8967ms | 0.648ms | 0.641–0.693ms | 历史复现 |
| Stress Order P99 | 1.61ms | 13.059ms | 见回归结果 | — | 本轮 Stress 重新执行 |

结论：

1. **源码版本/编译配置/输入模型一致**：基线提交以来业务与基准路径未变；Release 参数已验证；本轮 12 轮复现历史基线。
2. **非单一 Debug/Release 混淆**：Debug 二进制实测特征（12.6µs / 2.37ms / Flush 0.70ms）与验收记录（3.1µs / 4.9ms / Flush 1.9ms）不一致；不能简单归因于误用 Debug。
3. **外部竞争可解释同方向偏移**：E-Core 调度（Core P50 0.9µs、Journal P50 1.35ms）、12 路 CPU 竞争（Journal P50 1.85ms、Flush P50 0.95ms）、后台磁盘写（Journal P50 1.50ms、Flush P50 1.04ms、尾延迟 65ms）均产生可测退化；组合竞争（并发编译 + 磁盘写入 + 后台应用）在机制上可产生验收量级的退化。
4. **剩余不确定性**：验收 JSON 未保存测量二进制 SHA256、命令行、进程 CPU/亲和性、后台任务与磁盘状态；因此无法事后证明其精确组合原因。按规则标记为**未确认**，不编造结论。本轮已在新证据中补充二进制哈希、环境与全部轮次数据。

### 6.2 CoreLoop 状态规模与复制/校验成本

- `CoreLoop::step` 为异常安全采用“复制 `CoreState`/ID 序列 → 校验/应用 → `recompute` → `invariant` → `swap` 提交”。成本随订单/成交数量线性增长，并在每步产生动态分配。
- 证据：空状态 0.5–0.8µs；63 单 unfilled ReferenceMark P50 50µs；63 单/63 成交 filled 约 66µs；对应 state_copy 12–20µs、invariant 18–25µs；分配从 14 次/1.7KB 增至 771–1149 次/81–117KB。
- 归类：**已知设计成本（异常安全优先）**，受 `CapacityLimits` 上限约束，非性能回归；V0.9 不为此修改正式业务核心。对交易吞吐影响：在 V0.9 的 LocalSim 闭环中主要成本仍是 4 次 `FlushFileBuffers` 与 Journal 往返；但满状态高事件率场景应将其视为边界。

### 6.3 Journal/Coordinator/Worker 等待与唤醒

- 正常基准（12 轮）：`wait_pause` 前 2ms `yield`；Worker 在正常调度下通常在 2ms 内完成写+sync，因此未进入 sleep 回退；Journaled Order P50 约 1ms。
- CPU 饱和对照（24 路忙循环）：Journaled Order P50 升至约 18.3ms，而 `flush_total` P50 仅约 0.85ms；说明等待回退 `sleep_for(1ms)` 在 Windows 默认定时器量化下命中约 15.6ms 量化，叠加 CPU 调度抢占。`queue_signal_runtime_probe` 的 1ms CV 超时实测约 15.7ms 独立佐证该量化行为。
- 队列/唤醒正常水平：Soak/基准中 admission queue high water 仅 1、max in-flight 1、waiting push/pop 0（详见 Soak 节）；无持续积压。
- 归类：正常系统调度下为已知有界等待策略；CPU 饱和时放大显著，属于外部调度极限与 V1.0 可选事件通知优化项，不修改现有同步/持久化契约。

### 6.4 FlushFileBuffers 与后台磁盘竞争

- 正常基准 Flush 总 P50 约 0.65ms（4 次/订单），占 Journaled Order P50 约 64%；P99.9/Max 尾延迟常由单次 Flush 抖动或 OS 抢占主导。
- 后台磁盘持续写（WriteThrough+Flush）使 Flush P50 升到约 1.04ms、P99 约 2.6ms、P99.9 约 64ms，Journaled Order P50 约 1.50ms、Max 约 65ms；Core 路径几乎不受影响（P50 0.5µs）。说明磁盘竞争是 Journaled 路径主要外部敏感因素之一。
- 归类：外部存储 I/O 边界；未通过减少 Flush/提前 ACK 改善数字。

### 6.5 锁竞争、分配、缓存与 CPU 迁移

- Gate 为单 mutex 固定 64 槽，基准分段 gate update/enqueue/claim/commit 均 <1µs；Soak 中无 abort/unknown，不存在可证实的锁竞争瓶颈。
- Core 路径分配已由 allocation probe 量化（见 6.2）；非零且随状态线性增长，属于已知设计成本。
- 缓存 miss / IPC / 硬件计数器不可获取（未采集，明确记录）。
- CPU 迁移/P-E 调度影响由 affinity 对照实验确认：E-Core 使空状态 Core P50 0.9µs（1.8×）、Journal P50 1.35ms（1.44×）；Windows 默认调度下进程在 P/E 核间迁移可造成跨轮 P99/尾延迟差异。
- 温度/实际动态频率不可用；未将其作为已证实根因。

---

## 7. Phase F：最小必要修复

- **未发现需要修改业务逻辑、持久化契约、安全门禁或等待/同步语义的实际缺陷。** 主要波动可由外部环境竞争、P/E 调度、Windows 定时器量化与已知 CoreLoop 状态成本解释。
- 仅新增最小诊断能力：
  1. `LocalSimJournaledRuntime::coordinator_snapshot()` 只读访问器：使 Soak 能够通过既有 `JournalCoordinator::snapshot()` 观测 Worker 状态、Admission Queue 水位、写入/Durable/ACK 进度；不修改控制流、不授予权限、不参与生产发送决策。
  2. `--soak` 测试 Harness：复用既有 `LocalSimJournaledRuntime`、`make_runtime_config()` 与 `replay_journal_file()`，以 20 cycles/批（60/64 Gate 槽）、60s 窗口（约 50s 活跃 + 10s 空闲）、逐批正常 shutdown + Replay 验证 + 资源采样实现受控持续运行。
- 未做以下禁止操作：提前 Durable ACK、减少 Flush、放宽 Gate/风险检查、移除同步、无界队列、忽略样本、删除历史数据、为 Benchmark 特设生产路径、宣称硬实时。
- 未修改 Benchmark 百分位/统计口径；`--bench` 与现有诊断探针保持原样，以维持历史可比性。

---

## 8. Phase G：性能稳定性最终验收

| 强制验收条件 | 结果 | 证据 |
|---|---|---|
| 所有正常业务契约保持不变 | PASS | 未改业务源码；全量 CTest 763/763 三配置通过（见第 9 节） |
| 故障安全机制保持有效 | PASS | 未改 Journal/Gate/Risk/Worker 同步与失败语义；Dispatch Gate/崩溃恢复测试通过 |
| 持续运行无非预期业务失败 | PASS | 30 分钟 Soak 见第 5 节 |
| 无已发现的资源泄漏 | PASS | Soak 工作集/私有内存/句柄趋势见第 5 节 |
| 无无界资源增长 | PASS | 固定容量/有界队列；逐批 Journal 清理与累计字节线性 |
| 无死锁/活锁/Worker 失活 | PASS | Soak Worker/Coordinator 状态检查全部通过，无卡死/ACK 停滞 |
| 无持续无法解释的队列积压 | PASS | Soak queue high-water 最大值/等待计数见第 5 节 |
| 无持续无法解释的性能退化 | PASS | Soak 分窗口延迟/吞吐趋势见第 5 节 |
| 性能异常有明确分析结论或记录的不确定性 | PASS | 第 4/6 节；验收精确原因标记未确认 |
| 测量数据可复现、可追溯、含全部有效轮次 | PASS | 12 轮逐轮表 + 本地原始日志 + 新证据 JSON + 二进制 SHA |

**最终性能稳定性判定：PASS（受控 Release 条件）。**  
**V0.9 整体交付判定：CONDITIONAL PASS（生产/功能边界未变）。**

---

## 9. Phase H：完整回归

在最终源码（仅只读诊断访问器 + `--soak` 测试 Harness；业务源码未改）上，重新执行全新独立构建与全量回归；未删减、跳过测试或修改期望。

| 构建/专项 | 结果 |
|---|---|
| Debug 全新隔离构建 | `/W4 /WX` 零 C/C++ 告警；全量 CTest **763/763 PASS**（35.57s） |
| Release 全新隔离构建 | `/W4 /WX` 零 C/C++ 告警；全量 CTest **763/763 PASS**（30.41s） |
| MSVC ASan（RelWithDebInfo，`/fsanitize=address /Zi`，`/INCREMENTAL:NO`） | 全量 CTest **763/763 PASS**（125.62s）；日志中 `AddressSanitizer` 标记计数 **0**；链接器 `LNK4300`（ASan 元数据忽略 `/INCREMENTAL`）与 `MSB8029`（输出位于 `%TEMP%`）为环境提示，非代码告警 |
| Journal 持久化/Replay 专项（Release） | `CORE_REPLAY|JOURNAL|...` 聚焦套件 **319/319 PASS** |
| 跨进程崩溃恢复专项（Release，R2B4B label） | **20/20 PASS** |
| Dispatch Gate / LocalSim 专项（Release） | `R4_/GATE_/LOCALSIM_/DISPATCH_` **34/34 PASS** |
| LocalSim Demo（Release，新 Journal） | buy/sell/fills/cancel/gate 正常；`replay_status=2`、`replay_failure=0`、orders/trades/position=2 |
| Stress 512（Release，3 轮独立运行） | 每轮 `failures=0`、accepted=1024、risk_rejections=512、duplicate_fills=512；耗时 2.98–3.07s；order P50 988.4–989.8µs、P99 1465.9–1611.2µs、Max 13.15–20.14ms |
| 新增诊断路径回归 | `--soak` 在 30 分钟运行及短测中均通过；只读 `coordinator_snapshot()` 经全量编译/测试与 Soak 1,174 次状态检查；无现有测试回归 |
| Benchmark 口径回归 | 12 轮独立 `--bench` 可复现历史基线；未修改现有 Benchmark/探针口径 |
| GitHub Actions CI | `.github/workflows/ci.yml`（windows-2022：Debug build+CTest、Release build+CTest、Release Demo）在最终推送提交上验证；CI 不包含 ASan/性能/Soak（已在本地独立验证并记录）；最终状态见交付摘要 |

历史全量测试基数 763 项保持不变；新增能力位于诊断访问器与 Demo/Soak Harness，未增删 CTest 用例。

---

## 10. 剩余风险与未验证范围

- 30 分钟（或延长）持续运行仍是受控短中期测试，**不是生产级长期 Soak**；未验证数天/数周资源行为、故障率与长期漂移。
- 无真实 CTP/测试柜台/真实网络/真实交易所端到端延迟；LocalSim 结果不能外推实盘。
- 无物理掉电/撕裂写存储认证；进程终止/崩溃探针不等价于掉电。
- 无 TSan（MSVC 不提供，环境无 GCC/Clang/WSL 验证）；并发正确性依赖 ASan/现有测试与单写者契约。
- 无硬件性能计数器（IPC/cache miss/cycles）、真实温度/动态频率；单进程线程迁移/上下文切换未逐轮采集。
- P/E 核调度、Windows 定时器量化、存储 Flush 抖动与后台负载会造成毫秒级尾延迟；非硬实时、无生产 SLA。
- CoreLoop 状态复制/校验/动态分配随状态规模增长；满容量高事件率场景存在明确成本边界。
- Dispatch Gate 固定 64 槽且 permit 不回收；持续运行需 Runtime/Journal 生命周期切换；该限制已在 V0.9 文档记录，不属于本轮性能修复范围。
- 最新验收单次记录差异的精确原因因缺少当时测量二进制/隔离/负载证据而无法确认（已记录不确定性）。

---

## 11. 证据与可复现命令

- 本地原始输出（gitignored，未提交）：`project03/evidence-local/perf-stability-20261215/`
  - `bench/round_01..12.out`、`bench/rounds.json`、`bench/parsed_rounds.json`、`bench/cross_round_stats.json`
  - `affinity/p_core_01..05.out`、`affinity/e_core_01..05.out`
  - `background/cpu4_*`、`cpu12_*`、`cpu24_*`、`disk1_*`
  - `diagnostics/*.json`
  - `soak/soak_1800.out`、`soak/soak_1800.err`、`soak/soak_1800.pid.json`
- 精简机器可读证据（已提交）：`project03/docs/acceptance/2026-12-15-performance-stability-evidence.json`
- 历史最终验收证据（保留不动）：`project03/docs/acceptance/2026-12-15-final-evidence.json`

复现命令示例（Release 干净构建）：

```powershell
cd project03
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
.\build\Release\p03_r4_localsim_demo.exe --bench
.\build\Release\p03_r4_localsim_demo.exe --stress 512
.\build\Release\p03_r4_localsim_demo.exe --soak 1800
```

本报告及 README 中的所有性能结论均来自实际测量；不利/高尾延迟样本与历史数据均保留。
