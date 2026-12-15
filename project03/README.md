# PROJECT 03 — C++20 低延迟交易执行与 Journal 恢复基础设施

PROJECT 03 是一个围绕 **确定性交易核心、追加式 Journal、内部崩溃恢复、受控外部对账、安全发送门禁和 LocalSim 交易闭环** 构建的 C++20 工程。它面向 C++ 高性能交易系统工程师：代码优先使用强类型、整数价格/数量、单写者业务核心、显式状态机和可复现的故障注入测试，而不是依赖隐式运行时行为。

当前交付版本为 **V0.9（LocalSim 模拟交易系统）**。它**不是生产实盘系统**：

- 没有真实 CTP SDK、TraderAPI/MdAPI 连接、账户登录、真实下单/撤单或真实行情。
- 没有可签发的生产受信 `RecoveryCertificate`；生产 `JournaledDispatchGate` endpoint 永久关闭。
- 外部对账与 `SimulationDispatchAuthorization` 仅完成受控模拟/契约验证；真实外部账户、订单、成交、持仓、资金对账未实现。
- 未完成真实掉电、TSan、长期 Soak 或生产 SLA 验证。

设计契约与验收记录见 `docs/`；当前总报告见 `docs/PROJECT03_V09_FINAL_DELIVERY_REPORT.md` 与 `docs/PROJECT03_V09_FINAL_HARDENING_REPORT.md`。

---

## 架构概览

```mermaid
flowchart LR
    Market[ReferenceMark / 行情输入] --> Core[CoreLoop 单写者业务核心]
    Strategy[策略报价 / 确定性双边报价] --> Core
    Core --> Risk[Risk 预占/限额检查]
    Core --> OMS[OMS 订单状态机]
    Core --> Pos[四桶 Position / Funds]
    Core --> Coordinator[JournalCoordinator]
    Coordinator --> Queue[有界 Admission Queue]
    Queue --> Worker[JournalWorker]
    Worker --> Writer[JournalWriter]
    Writer --> File[JournalFile / Win32 FILE_FLAG_WRITE_THROUGH]
    Worker --> Durable[Durable / ACK 前缀]
    Durable --> Gate[JournaledDispatchGate]
    Recovery[Recovery / Replay Scanner] --> File
    Gate --> Sim[LocalSimVenue]
    Sim --> Reports[Working / Trade / Cancel 回报]
    Reports --> Coordinator
    Core --> Replay[CoreReplay 确定性重放]
    R3[Recovery Evidence / Reconciliation] --> Gate
```

### 主要模块

| 模块 | 路径 | 职责 |
|---|---|---|
| 强类型与错误 | `include/p03/types.hpp` | 强 ID、整数数量/价格、交易日、证据来源、溢出检查 |
| 参考数据 | `reference_data.*` | 合约价格/数量约束、交易日历 |
| 业务核心 | `core.*` | `CoreLoop::step` 唯一业务写入口；事务候选状态、风险、OMS、持仓、资金、停止/跨日 |
| OMS / Risk / Funds / Position | `oms.*`、`risk.*`、`funds.*`、`positions.*` | 订单四维状态、风险限额与预占、资金覆盖证据、四桶持仓 |
| 成交账本 | `ledger.*` | `TradeKey` 经济成交去重与冲突/异常账本 |
| Journal 格式/文件 | `journal_format.*`、`journal_file*`、`journal_writer.*` | 追加式批/记录格式、CRC、WAL 式文件写入与 Durable 同步 |
| Coordinator/Worker | `journal_coordinator.*`、`journal_worker.*` | Input Durable/ACK → Step → Decision Durable 的线性化驱动；有界队列 |
| Scanner / Replay | `journal_scan.*`、`core_replay.*` | 只读前缀扫描、Marker/Config/Anchor、Decision/Digest 验证、确定性 CoreState 重放 |
| R3 Evidence / Reconciliation | `r3_*.hpp/.cpp` | 受信身份形状、覆盖证据、FakeSource、OMS/成交/持仓/资金对账、Candidate 纯判定 |
| R4 Dispatch Gate | `journaled_dispatch_gate.*` | Journal ACK/durable、Kill/claim 线性化、Generation/Fence、LocalSim-only 模拟授权 |
| LocalSim Runtime | `local_sim.*`、`local_sim_journaled_runtime.*` | 模拟对手方、Journaled 订单/撤单/成交回报闭环、Replay 验证 |
| Demo / Probe | `tests/r4_localsim_demo.cpp`、`r4_localsim_probe.cpp` | 可运行 Demo、分段 Benchmark、短压测、真实子进程崩溃恢复探针 |

---

## 完整数据流

```text
ReferenceMark / 策略报价
  → CoreLoop::step（单写者，候选状态事务）
  → Risk / OMS / Position / Funds
  → JournalCoordinator::submit
       ├─ Input batch 编码 → Admission Queue → Worker → File write + sync
       ├─ Input Durable 等待 + ACK
       ├─ CoreLoop step
       ├─ Decision batch 编码 → Worker → File write + sync
       └─ Decision Durable 等待（可选 StateDigest）
  → JournaledDispatchGate
       ├─ 检查 Journal ACK/durable、Decision boundary
       ├─ 检查 Kill/Latch/Recovery/Loss/EvidenceFence
       └─ Claim → Commit（单 mutex 线性化）
  → LocalSimVenue.receive
  → WorkingReport / TerminalReport / TradeReport / CancelReport
  → 再次经 JournalCoordinator 持久化并驱动 CoreLoop
  → 持仓/资金更新
  → 新进程 Journal Replay（只读扫描 + 确定性重放）
```

### Journal 与恢复机制

- Journal 是追加式文件，包含 Header、Recovery Marker、Business Input/Decision/StateDigest/Report 批记录与边界/CRC。
- Coordinator 的顺序是 **Input Durable + ACK → Step → Decision Durable**；未完成规定持久化前缀不会进入发送门禁。
- Replay 使用 R1 Scanner 验证完整前缀，再从 Marker 的 Config/Anchor 重新构造隔离 `CoreLoop`，逐事件重放并比较 `StepResult`/Digest。
- R2 已完成条件性内部崩溃恢复封板；恢复保证限定于 **Producer 已退出、Journal 静止、Recovery 独立只读打开** 的输入条件。Owner ACK 不能仅从 Journal 字节反推。
- 真实外部对账、受信生产身份、有效 `RecoveryCertificate` 属于 V1.0/R5 范围，当前未实现。

### 安全发送门禁

- `JournaledDispatchGate` 只在单 mutex 下线性化 `enqueue/claim/commit/Kill`。
- `Kill` 先于 claim 时未提交 permit 全部中止；claim 后 Kill 使 commit 失败；commit 后 Kill 不撤销已进入外部调用的操作，标记 `unknown_after_commit`，不自动重试。
- Production endpoint 没有有效 `RecoveryCertificate` 时永久关闭；`Candidate`、FakeSource 或调用方布尔值不能伪造生产信任。
- LocalSim 使用独立 `SimulationDispatchAuthorization`，绑定 `p03.localsim.v1` profile/session 与模拟 endpoint；不能用于 CTP production，不绕过 Kill/Latch、Journal ACK 或 EvidenceFence。

---

## 构建

### Windows / MSVC（当前验证环境）

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

Release：

```powershell
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

MSVC ASan（RelWithDebInfo）：

```powershell
cmake -S . -B build-asan -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_BUILD_TYPE=RelWithDebInfo `
  -DCMAKE_CXX_FLAGS="/fsanitize=address /Zi" `
  -DCMAKE_EXE_LINKER_FLAGS="/INCREMENTAL:NO"
cmake --build build-asan --config RelWithDebInfo
$env:PATH = "C:\Program Files\Microsoft Visual Studio\2022\...\VC\Tools\MSVC\<version>\bin\Hostx64\x64;$env:PATH"
$env:ASAN_OPTIONS = "abort_on_error=1"
ctest --test-dir build-asan -C RelWithDebInfo --output-on-failure
```

> 当前验证使用 MSVC 2022 + `clang_rt.asan_dynamic-x86_64.dll`；Linux/GCC/Clang 的 `-DP03_SANITIZE=ON` 路径在 CMake 中保留，但本轮未在 Linux 上复验。

---

## Demo / Benchmark / Stress

从 `project03/` 目录：

```powershell
# 默认 Demo：双边报价、部分/完全成交、撤单、Replay
.\build\Release\p03_r4_localsim_demo.exe

# 分段 Benchmark（CoreLoop + Journaled Order + Gate/Journal/Flush 分段）
.\build\Release\p03_r4_localsim_demo.exe --bench

# 短时压力测试（连续报价/撤单、部分/完全成交、重复成交、风险拒绝）
.\build\Release\p03_r4_localsim_demo.exe --stress 512

# 指定 Journal 路径
.\build\Release\p03_r4_localsim_demo.exe --journal .\demo.journal
```

Demo 输出示例：

```text
buy_error=0 buy_order=1 buy_permit=1
sell_error=0 sell_order=2 sell_permit=2
fill1_error=0 fill2_error=0
cancel_error=0 cancel_reports=2
venue_positions=2 ... gate_total=3 returned=3 ...
replay_status=2 replay_failure=0 replay_orders=2 replay_trades=2 replay_position=2
```

`--stress 512` 实测（Release，短时负载，不是长期 Soak）：

```text
stress_cycles=512 stress_accepted_orders=1024 stress_risk_rejections=512
stress_duplicate_fills=512 stress_failures=0 stress_elapsed_s≈3
stress_order  n=1024 p50≈0.98ms p95≈1.25ms p99≈1.61ms
stress_cycle  n=512  p50≈5.4ms  p95≈6.2ms  p99≈22.4ms
```

---

## 性能基线

环境：Intel Core i7-14650HX（16C/24T），Windows 11 10.0.26300，16 GB RAM，MSVC Release 构建，单进程 Demo `--bench`；无真实 CTP/网络。

| 指标 | 实测（Release） | 边界 |
|---|---|---|
| CoreLoop Step | P50≈0.5μs，P99≈0.7μs，P99.9≈1.6μs，≈1.79M/s | 纯内存，n=1,000,000，不含 Journal |
| Journaled Order | P50≈1.01ms，P99≈1.56ms，≈934/s（优化后基线） | 含 SubmitOrder + WorkingReport 的 Journal/ACK/Gate/LocalSim，n=1024 |
| FlushFileBuffers | 4 次/订单，总 P50≈0.65ms | 与 Journaled Order 同条件分段 |
| Dispatch Gate | Claim/Commit P50 亚微秒级 | 固定 64 槽、无新线程 |
| Stress 512 cycles | 0 失败；订单 P50≈0.98ms，P99≈1.61ms | 短时负载，Release；见 `docs/PROJECT03_V09_FINAL_DELIVERY_REPORT.md` |

历史对比：V0.9 初版 Journaled Order P50≈63ms；定位到 `JournalCoordinator` 等待轮询的 `sleep_for(1ms)` 在 Windows 定时器量化下约 15.6ms/次后，改为 2ms yield 自旋 + 1ms 回退，P50 降至约 1ms 量级，吞吐提升约 59×。该优化未改变 Journal 格式、Durable/ACK 或写序，未减少 Flush。

> 测量为短时基线，不代表长期 Soak 或生产 SLA；P99.9 小样本尾部有限，详见交付报告。

---

## 测试矩阵

| 范围 | 基线 |
|---|---|
| Debug 全量配置 | 763/763 PASS |
| Release 全量配置 | 763/763 PASS |
| MSVC ASan 全量 | 763/763 PASS，无 ASan marker |
| `/W4 /WX` | 零告警 |
| R4 Gate/LocalSim 专项 | 7/7 PASS |
| R3 相关专项 | 159/159 PASS |
| 专项覆盖 | Journal 格式/Writer/File/Worker/崩溃探针、Scanner、Codec、Coordinator、Replay、OMS/Risk/Funds/Position、R3 证据/对账/Candidate、R4 Gate/LocalSim/崩溃恢复 |

当前全量证据位于 `evidence-local/`（本地忽略目录）；正式报告位于 `docs/`。

---

## 当前版本真实限制

- **无真实 CTP**：无 SDK、TraderAPI/MdAPI、账户登录、真实行情、真实下单/撤单；`SdkUnavailable` 保留。
- **无生产受信 RecoveryCertificate**：生产 `JournaledDispatchGate` 永远关闭；Candidate 不是发送授权。
- **无真实外部对账**：外部证据仅 Fake/受控模拟；没有真实订单/成交/持仓/资金与外部报表对账。
- **无 EmergencyCancel 特殊路径**：现有撤单在 Gate 内处理，未扩展 ADR008 特殊权限。
- **无物理掉电/TSan/长期 Soak/生产 SLA**：进程终止不等于掉电；ASan 覆盖正常退出路径，强杀 Producer 不经过退出期检查。
- **性能为短时基线**：Journaled 订单仍包含 4 次真实 Flush；未声明端到端低延迟 SLA。
- **状态边界**：`ReplayResult`/`Candidate`/`ReadyPaused` 均不等于外部交易事实或实盘发送许可。

下一阶段（V1.0/V1.x）必须接入真实受信身份、CTP 只读/交易测试环境、外部覆盖证据、有效 RecoveryCertificate、生产 Gate 与掉电/TSan/Soak 验证；详见 `docs/PROJECT03_V09_FINAL_DELIVERY_REPORT.md` §9。
