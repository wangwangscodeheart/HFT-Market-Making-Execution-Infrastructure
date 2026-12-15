# PROJECT 03 V0.9 最终交付报告：R4 安全发送门禁与 LocalSim 交易闭环

日期：2026-12-14（Asia/Tokyo）  
任务编号：`M1D-R4-V09-FINAL-DELIVERY`  
仓库：`D:\HFT Market Making & Execution Infrastructure`  
性质：R4 最终独立验收、性能诊断/最小优化、LocalSim V0.9 条件性交付。**未接入真实 CTP，未签发有效 RecoveryCertificate，未放行生产 DispatchGate；未 push/reset/clean。**

---

## 0. 最终结论

**最终结论：CONDITIONAL PASS。**

- R3 已于 commit `a1f69ffaf4e3c5dbf28079990dbc8dc81eabdc42` / tag `project03-m1d-r3-conditional-sealed` 条件性封板。
- R4 JournaledDispatchGate、LocalSim-only SimulationDispatchAuthorization、Journaled LocalSim Runtime、Demo、进程崩溃 Probe 与故障/并发测试通过独立验收；无 P0/P1。
- 完整 LocalSim 交易闭环可运行、可演示、可压测、可故障注入、可从 Journal Replay。
- 性能瓶颈已定位并完成契约内最小修复：主要耗时不是 FlushFileBuffers，而是 Coordinator 等待轮询中的 `sleep_for(1ms)` 在 Windows 定时器量化下约 15.6ms/次；改为 2ms yield 自旋 + 1ms 回退后，Journaled Order P50 从约 63ms 降至约 1.01ms，吞吐从约 15.7/s 提升至约 934/s。
- 条件：有效 RecoveryCertificate、生产 CTP endpoint、真实 CTP SDK/查询/发送、TSan、真实掉电/Soak/SLA 仍未完成；V0.9 仅是模拟交易系统，不是生产实盘系统。

---

## 1. R4 独立验收结论

已审查真实源码、V1.1、ADR001–010、R0 Recovery/Dispatch 契约、R4 实施报告与测试断言：

- **Durable/ACK → Dispatch claim**：Gate `claim`/`try_commit_call` 重新检查 `acknowledged_sequence`、`durable_sequence` 与 `last_decision_boundary`；未 ACK/未 durable/decision 未 durable 均拒绝。
- **Kill/claim 线性化**：单一 mutex 保护；Kill 先于 claim 时 queued/claimed permit 中止且不进入外部调用；claim 后 Kill 使 commit 失败；commit 后 Kill 不撤销已承诺调用，标记 `unknown_after_commit`，不假装可撤回。
- **重复 claim/commit**：permit 状态机拒绝第二次；每 permit 最多一次外部调用。
- **UnknownSend/未知 commit**：`mark_call_unknown` 保留在途/未知，不自动重试；`call_returned` 记录结果。
- **RecoveryEpoch/LossGeneration/LatchVersion/EvidenceFence**：claim/commit 逐项匹配；不一致 fail-closed。
- **Journal/Worker 失败**：fault/worker 非 Running 关闭 gate；新 claim Halted/Blocked。
- **容量/OOM/异常**：Gate 固定 64 槽；Runtime/Coordinator 路径有界；OOM 不产生成功 Candidate/Gate 授权。
- **崩溃恢复**：真实子进程 `TerminateProcess(0xC3E0)` 后新进程 Replay Complete，Journal 前后字节一致。
- **SimulationDispatchAuthorization**：
  - 仅接受 LocalSimulation endpoint + `p03.localsim.v1` profile/session；
  - `production_trust=true`、`simulation_only=false`、错误环境/profile/session 拒绝；
  - CTP production endpoint 拒绝模拟授权；
  - `enqueue_production` 恒 `ProductionCertificateUnavailable`，`production_certificate_valid` 布尔不用于打开生产；
  - Candidate 不是 Gate 授权类型，不能替代有效 RecoveryCertificate；
  - 不绕过 Kill/Latch、Journal ACK/durable、EvidenceFence 或风险/OMS。
- 未发现 P0/P1。

---

## 2. LocalSim Demo 运行方式

Release/Debug 可执行入口：

```powershell
project03/build/Release/p03_r4_localsim_demo.exe
project03/build/Release/p03_r4_localsim_demo.exe --bench
project03/build/Release/p03_r4_localsim_demo.exe --journal <path>
```

默认 Demo 输出（实测）：

```text
buy_error=0 buy_order=1 buy_permit=1
sell_error=0 sell_order=2 sell_permit=2
fill1_error=0 fill2_error=0
cancel_error=0 cancel_reports=2
venue_positions=2 venue_frozen=0 venue_orders=2 venue_trades=2 venue_available=999796
gate_total=3 returned=3 aborted=0 open=1 kill=0
replay_status=2 replay_failure=0 replay_orders=2 replay_trades=2 replay_position=2
```

Demo 展示：

- 参考价 → 双边买/卖报价 → CoreLoop/风控/OMS → Journal Durable/ACK → Gate → LocalSim。
- 订单 Working、部分/完全成交、成交后持仓/资金变化、撤单成功、重复成交去重、撤单失败（LocalSim CancelReport Rejected）。
- 风险拒绝不进入 Gate；Kill 后新单阻断；重复 claim/commit 拒绝；缺少授权拒绝；崩溃后内部 Replay。
- 无 GUI/Web/真实 CTP。

---

## 3. 完整业务闭环

```text
ReferenceMark/行情参考
→ 双边策略报价（Demo 确定性报价 helper）
→ JournalCoordinator/CoreLoop
→ Risk/OMS
→ Journal Input Durable/ACK → Decision Durable
→ JournaledDispatchGate SimulationAuthorization
→ LocalSimVenue
→ WorkingReport/TerminalReport/TradeReport
→ Journal Durable/ACK → CoreLoop 持仓/资金
→ Journal Replay（新进程/只读/Complete）
```

证伪/阻断路径：

- 无授权：仿真授权缺失/环境错误/生产授权缺失 → Gate 拒绝，无外部调用。
- 风险拒绝：CoreLoop 拒单，不发 Permit。
- Kill：Gate 关闭/中止未提交 permit；已提交未知保留 `unknown_after_commit`，不自动重试。
- 崩溃：Probe 子进程终止后 Replay Complete，订单1、成交1、今多1；Journal SHA/字节不变。

---

## 4. 安全不变量

1. 未经 Journal Durable/ACK 与 Decision durable 边界，不进入 Dispatch Path。
2. Gate 只在单 mutex 下线性化 Claim/Commit/Kill；Kill 不可被后续 claim 绕过。
3. 已进入不可撤回调用的 permit 保留 committed/unknown；不假装 Kill 撤销；不自动重试。
4. 生产 endpoint 无有效 RecoveryCertificate 时永久关闭；Candidate/布尔标志/模拟授权不能伪造生产信任。
5. 模拟授权绑定 LocalSim endpoint/profile/session，不能用于 CTP production。
6. EvidenceFence/RecoveryEpoch/LossGeneration/LatchVersion 不匹配、journal fault、worker stop、过期、重复、容量满均 fail-closed。
7. 风险拒绝、OMS 拒绝、Journal 失败不产生发送。
8. 不自动清除 Kill/Latch/AuditIncomplete；不自动重放旧订单；不自动撤单重试。
9. LocalSim 不产生真实网络/CTP/账户登录/真实发送。

---

## 5. 性能分段测量与瓶颈

环境：Intel Core i7-14650HX（16C/24T），Windows 11 10.0.26300，RAM 16,478,072 KB，Release 构建，单进程 Demo `--bench`；无真实 CTP/网络。  
测量边界：CoreLoop 纯内存 step；Journaled Order 包含 SubmitOrder + WorkingReport 的 Journal/ACK/Gate/LocalSim，非纯 CoreLoop，也非完整多事件交易 SLA。

优化前（Release，n=1024，4 笔预热，批次 64）：

```text
bench_journaled_order n=1024 p50=63019.2us p95=64092.8us p99=64409.7us p999=78656.9us max=109876us throughput=15.6873/s
bench_journal_input n=1024 p50=31522.8us
bench_flush_total n=1024 p50=1850.3us (flush_calls=4/order)
bench_write_total n=1024 p50=1591.3us
bench_report_journal n=1024 p50=31482.8us
bench_gate_update p50=8.8us
bench_gate_enqueue p50=5.9us
bench_venue_call p50=35.8us
```

结论：FlushFileBuffers 总计 P50 仅约 1.85ms/order，写约 1.59ms；并非 63ms 主因。`journal_input` 与 `report_journal` 各约 31.5ms，对应 `JournalCoordinator` 内每次 `wait_durable`/`acknowledge` 的 `sleep_for(1ms)` 在 Windows 默认计时器量化下约 15.6ms，每次 submit 两次等待（订单阶段 + 回报阶段）合计约 60ms。非磁盘/Fsync 主因。

最小优化（不改持久化格式/ACK 语义/写序）：

- `journal_coordinator.cpp` 的等待轮询改为 `wait_pause`：前 2ms 使用 `yield` 自旋，之后回退 1ms sleep；保留原超时、故障检测、Durable/ACK 边界与全部同步语义。
- 未修改 Journal 格式、Writer/Worker/File、CoreLoop、Gate 协议、Runtime 契约；未减少 Flush；未提前 ACK。

优化后（同环境、同负载、同 n）：

```text
bench_core_step n=1000000 p50=0.5us p95=0.6us p99=0.7us p999=1.6us max=134.6us throughput=1,788,630/s
bench_journaled_order n=1024 p50=1010.2us p95=1211us p99=1562.5us p999=2505.9us max=2580.4us throughput=934.5/s
bench_journal_input p50=491.9us
bench_gate_update p50=0.7us
bench_gate_enqueue p50=0.7us
bench_gate_claim p50=0.2us
bench_gate_commit p50=0.1us
bench_venue_call p50=5.7us
bench_report_journal p50=493.1us
bench_flush_total p50=649.1us (4 calls/order; p99=907.1us)
bench_write_total p50=205.7us
```

优化前后对比：Journaled Order P50 约 63.0ms → 1.01ms（约 62×），吞吐约 15.7/s → 934/s（约 59×）；CoreLoop P50 约 0.5us 未变。优化后主要成本为 4 次真实 flush（约 0.65ms P50）与 Journal/Worker 往返/编码/等待；未伪造 durable 或删减必要 flush。  
样本限制：P99.9 在 1024 样本下尾部样本较少，为近似值；Core 1,000,000 样本、Journal 1024 有效样本；非生产 SLA 结论。

---

## 6. 全量验证结果

| 配置 | 结果 |
|---|---|
| Debug | **763/763 PASS**，exit 0；聚合 761/0/99,723 |
| Release | **763/763 PASS**，exit 0；聚合 761/0/99,725 |
| MSVC ASan | **763/763 PASS**，exit 0；聚合 761/0/99,717；stderr 0；无 ASan marker |

- `/W4 /WX`：三配置 warning C=0、error C=0、error LNK=0。
- R4 专项 7/7；R4+R3/核心相关专项 159/159。
- ASan：`/fsanitize=address /Zi`、`/INCREMENTAL:NO`、`ASAN_OPTIONS=abort_on_error=1`。
- TSan 未执行（MSVC 不提供；环境无 clang/g++/WSL）。
- 证据：`project03/evidence-local/r4/20261214_{debug,release,asan}/`、`20261214/`、`demo_bench_release_preopt.log`、`demo_bench_release_optimized.log`。

---

## 7. 剩余风险与限制

### P0/P1

无未解决 P0/P1。

### P2

1. **有效 RecoveryCertificate 仍不可签发**；生产 DispatchGate 永远关闭；当前只有 LocalSim-only SimulationDispatchAuthorization。
2. 真实 CTP SDK/只读查询/发送/账户登录/外部覆盖协议不存在；`SdkUnavailable` 保留。
3. R2 Marker recovery/loss/latch 仍为 0；生产受信身份/Generation/Audit 来源未建立。
4. EmergencyCancel 特殊 ADR008 路径未实现；当前撤单也在同一 Gate 内，Kill 后阻断，未扩大特殊权限。
5. 无 TSan、真实掉电、Soak、生产 SLA。
6. R2 Coordinator 等待轮询优化修改了 `journal_coordinator.cpp`（仅等待调度，不改协议/ACK/写序）；R2 封板 tag 仍指向旧 commit，R4 提交包含该性能修复，需独立验收确认。
7. 性能样本中 Journal P99.9 尾部样本有限；热路径分配未做 allocator 计数；队列 high-water 未单独采集。
8. 模拟订单 reservation 由 LocalSim profile 派生，未验证真实 OMS reservation 映射；仅模拟。

### P3

- Demo 使用确定性双边报价 helper，不复用 Coordinator 内部 CoreLoop 的 QuoteStrategy。
- R4 故障注入在 Gate 证据层覆盖 Journal ACK/durable/decision/worker fault；Runtime 内 Writer 故障/OOM allocator 注入未单列。
- 默认 Demo 临时 Journal 未自动清理（可 `--journal` 指定）。
- 性能诊断工具 TimingIo 为 Demo 测量用，不进入生产路径。

---

## 8. V0.9 交付边界

**已交付/可宣布：**

- C++ 模拟交易系统（V0.9）。
- 低延迟内部交易核心（CoreLoop 纯内存 P50≈0.5us）。
- OMS、风险控制、四桶持仓、资金、Journal 持久化、条件性内部崩溃恢复。
- 模拟外部对账、安全发送门禁、LocalSim 完整业务闭环。
- 可运行 Demo、可重复崩溃 Probe、初始性能基线与优化前后数据。

**不得宣布：**

- 真实 CTP / 实盘交易能力。
- 生产可信 RecoveryCertificate / 真实外部账户对账。
- 未验证的 EmergencyCancel 特殊路径。
- 物理掉电安全 / TSan / 长期 Soak / 生产 SLA。

---

## 9. V1.0 所需 CTP SDK、外部可信证据与测试环境清单

1. 真实 CTP SDK：匹配的 `ThostFtdcUserApiStruct.h`/`ThostFtdcUserApiDataType.h`/`ThostFtdcTraderApi.h`/`ThostFtdcMdApi.h`、`thosttraderapi_se.dll`/`thostmduserapi_se.dll`、版本号、许可证、目标架构（x64）与调试/发布库。
2. 测试环境：仿真/测试柜台地址、经纪商代码、投资者账号、AuthCode/AppID、前置地址、交易日历、合约列表、结算/查询权限；独立授权，不复用生产账户。
3. 只读查询验证：委托、成交、持仓、资金查询的真实响应样本、分页/缺页/空结果/断线/重连/会话/交易日边界。
4. 外部覆盖协议：共同水位/查询边界/原子快照能力确认；不能证明时保持 NeedsReview。
5. 受信身份与 Generation：账户/环境/会话/WriterEpoch/RunId/RecoveryEpoch/LossGeneration/LatchVersion 权威来源与单调持久化。
6. 有效 RecoveryCertificate：类型、签发者、受控存储/签名/撤销/失效与独立验证；不得由 Candidate/Fake/布尔冒充。
7. 生产 JournaledDispatchGate：真实 Certificate 验证、Journal ACK/durable、Kill/Latch、外部证据、发送前重验；真实发送属 R5 独立授权。
8. 验证：真实 CTP 只读集成测试、TSan/等价并发验证、掉电/torn write、Soak、性能 SLA、独立安全审查。

---

## 10. Git 封板

R4 条件性封板使用显式文件集，不包含 `.idea/`、`tests/test_header_compile.cpp`、evidence-local、构建产物；不覆盖 R2/R3 tag；不 push/reset/clean/force。

- commit message：`milestone(project03): conditionally seal R4 LocalSim trading system`
- annotated tag：`project03-v0.9-localsim-conditional-sealed`
- 最终 commit/tag 精确对象 ID 因报告包含在 commit 内无法自引用，以 annotated tag 消息与 `evidence-local/v09/seal_objects.txt` 为准。
- 预提交源码 SHA256（关键）：

```text
89BBB8DE9B72D978AD1E4DE246AE868B4BB25C0A07E686D37779280619116719  project03/CMakeLists.txt
DB026C36F9A788CD0BDD0D3C165A57FE860E54A18CC0C82813CF1F8D399C6C05  project03/src/journal_coordinator.cpp
FB7FB408E302C04BD53A2A62B9767B8EF0A5ED9F1D36017A5F6832DE6FD8287A  project03/include/p03/journaled_dispatch_gate.hpp
822703994D7E163911DB132A86ECD39FA0857956208D3A66495BF236FCC6C658  project03/src/journaled_dispatch_gate.cpp
D0C2E419EEF7A26089E001C2406E369BA829DD904B4A230B3101BEAAA1536072  project03/include/p03/local_sim_journaled_runtime.hpp
DA231E60373DF28E1B263ACCFEECB5EB2E804A9FB3921E9979F0D8B5B5608D83  project03/src/local_sim_journaled_runtime.cpp
0CADB0726DB0FB0DE8E4ED65E9FCF370F1C56D2143F852D4D38F96A64E4D7353  project03/tests/r4_dispatch_tests.cpp
6D4EB84FD897ABC1948E1CA29243E2B24A080DD5420CAB7BCFECD9C59420DEBC  project03/tests/r4_localsim_demo.cpp
0708C189F1141563059331D00F6C6F24F20C44DB148C7FA454FFCF29A1A929BB  project03/tests/r4_localsim_probe.cpp
```

---

## 11. 最终判定

**CONDITIONAL PASS。**

V0.9 模拟交易系统已完成 R4 独立验收、LocalSim 完整闭环、安全门禁、崩溃恢复、性能诊断与优化、三配置全量验证；无未解决 P0/P1。条件为真实 CTP/生产证书/受信外部证据/TSan/掉电/Soak 仍未完成，且 R4 条件性封板需独立确认。完成后暂停，不自动进入真实 CTP/R5。
