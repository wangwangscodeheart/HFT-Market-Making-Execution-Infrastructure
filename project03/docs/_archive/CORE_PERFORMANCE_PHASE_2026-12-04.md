# 性能第三切片统一收口报告

日期：2026-12-04（Asia/Tokyo）。范围：性能第三切片两批工作的统一核验、证据复核、Debug/Release 回归、独立 ASan 和 M1C 风险排序。未做 CoreLoop 优化，未进入 M1C，未新增诊断框架，未修改生产业务逻辑。

## 1. 基线与修改边界

| 项目 | 核验结果 |
|---|---|
| HEAD | `f1bb5ac46533f4f5d0f78d72077c6620f9ed446b` |
| `origin/main` | 同一 commit；`git ls-remote` 已核对 |
| 分支 | `main` |
| 已跟踪改动 | 仅 `project03/CMakeLists.txt`，新增两个诊断目标 |
| 未跟踪 | `.idea/`；两批 diagnostics / capture / validation / docs |
| `project03/src/`、`include/`、`tests/` | `git diff` 无改动 |
| V1.1 | SHA256 与 `freeze-2026-11-11` 清单一致：`95edf48d...e2af` |
| ADR001–ADR010 | 10/10 哈希与基线一致 |
| 提交/推送 | 未提交、未 push |

新增目标：`p03_core_attribution_probe`、`p03_queue_signal_runtime_probe`。没有新队列实现，没有替换 mutex/CV，没有 JournalWriter/WebBridge/CTP。

## 2. 诊断与证据复核

| 项目 | 结果 |
|---|---|
| 第一批归因 | 111 档 × 500 样本 × 5 进程；每进程 55,500；合计 277,500 |
| 第二批 Queue/WorkSignal/Runtime | 29 档 × 500 × 5；每进程 23,500；合计 117,500 |
| 原始单位 | 两份原始 JSON 均为 `nanoseconds`；报告换算为 microseconds |
| 重跑校验 | 两批共 10 份原始输出全部通过各自 checker |
| 负控 | 归因 50；Queue/WorkSignal/Runtime 53 |
| Summary 复核 | 归因 28 个选中档、Queue/Runtime 29 个档逐项重算 P50/P95/P99 与 observations，0 不一致 |
| Checksums | 归因 55/55、Queue 57/57、ASan 9/9 文件匹配 |
| 环境身份 | 两份 capture 均含 machine-before/after、power scheme、toolchain、compiler、flags、node version、源码归档与 binary hash |
| 二进制/源码 | capture 记录与实际 binary hash 一致；source-before/after 均 PASS |
| P99.9 | 两批均明确标记不支持；没有伪造尾部结论 |

证据目录：

- `evidence-local/2026-12-04-attribution-capture-02/`
- `evidence-local/2026-12-04-queue-capture-01/`
- `evidence-local/2026-12-04-asan-msvc/`

## 3. 已证明结论

### 核心归因（第一批）

63 背景订单、五轮合并 P50 / P99（microseconds）：

| 测量 | unfilled | filled |
|---|---:|---:|
| `CoreState` copy | 12.9 / 17.5 | 20.1 / 27.1 |
| `invariant` | 18.7 / 22.3 | 25.0 / 41.8 |
| `whole_step_control` | 44.1 / 73.6 | 62.0 / 86.2 |
| `risk_resources` | 1.1 / 1.5 | 1.1 / 1.3 |
| `funds_replace_resources` | 3.0 / 4.3 | 3.0 / 3.4 |
| `canonical_state`（外部审计，不属于 step） | 326.1 / 529.3 | — |

- 状态规模是完整 step 的主要成本轴；本校准对照 0→63 订单，P50 从 0.6 μs 升至 44.1 μs。
- `CoreState` 复制和 `invariant` 都是实质成本，但不是可相加的完整 step 分解。
- Risk/Funds/Position/Ledger 单操作本身为亚微秒到数微秒级；成本主要来自复制、重算和检查组合。
- `canonical_state` 远高于 step，不能加入核心热路径。

### 队列与信号（第二批）

五轮合并 P50 / P99（microseconds）：

| 场景 | P50 | P99 |
|---|---:|---:|
| 1P1C residence | 10.7 | 130.1 |
| 2P1C residence | 18.7 | 174.2 |
| 1P1C enqueue | 0.1 | 4.1 |
| full reject | <0.1 | 0.1 |
| close drain | 0.5 | 0.7 |
| wait wake-to-pop | 1.0 | 13.7 |
| WorkSignal notify wake | 1.6 | 11.3 |
| WorkSignal close/no-notification wake | 0.9 | 4.3 |

- 1P1C/2P1C 2,000 次/进程有界传递完成；FIFO、满拒绝、关闭、排空、5 秒截止均未死锁。
- 队列调用本身约 0.1 μs 中位；主要等待来自 CV 调度/唤醒。
- WorkSignal 无 timed wait API，timeout 不可测；timeout 由 Queue 覆盖。

### RuntimeRoundtrip（第二批）

LocalSimulator，不是交易所/CTP。P50 / P99（microseconds）：

| 阶段 | P50 | P99 |
|---|---:|---:|
| accept submit step | 14.5 | 28.3 |
| accept ready | 14.8 | 92.1 |
| accept pump step | 13.5 | 23.2 |
| accept roundtrip | 28.6 | 110.2 |
| fill submit step | 14.4 | 26.1 |
| fill pump step | 15.8 | 30.4 |
| fill roundtrip | 30.6 | 104.9 |
| finish step | 20.8 | 102.8 |

- owner-applied roundtrip 约为 28.6/30.6 μs P50；尾部约 110/105 μs P99。
- `post_submit_inferred` 只是 owner 观测的 submit 后等待，可能为 0，包含 worker 调度、内部队列、回报投递和轮询，**不是 worker-only 执行时间**。
- worker-only、LocalAdapterSession 内部队列驻留和 report-delivery 时间仍不可直接测量。

## 4. 超时平台现象复核

对现有 `BoundedQueue` 的临时补充探针（20 样本/档，MSVC `/O2`，容量 1，`pop_until`/`push_until`）得到：

| deadline | 实测中位 |
|---:|---:|
| 0 ms | 0 ms |
| 1 / 5 / 10 / 15 ms | 约 15.8–15.9 ms |
| 16 / 20 ms | 约 30.9–31.9 ms |
| 50 ms | 约 62.7 ms |

这与 Windows condition-variable 等待粒度约 15.6 ms 一致；1 ms deadline 实测约 15.8 ms 是**平台观测**，不是已证明的队列缺陷。该补充结果保存在 `2026-12-04-queue-capture-01/timeout-platform-recheck.txt`。

## 5. Debug / Release / ASan

| 验证 | 结果 |
|---|---|
| Debug 全量 | 345/345 CTest；345 例 / 93,924 检查 / 0 失败 |
| Release 全量 | 345/345 CTest；345 例 / 93,924 检查 / 0 失败 |
| ASan 全量 | 独立 MSVC Debug build，`/fsanitize=address`；345/345；无 ASan 报告；stderr 空 |
| ASan diagnostics smoke | 归因 1,110 样本、Queue/Runtime 470 样本均通过 checker |
| UBSan / TSan / LSan | 未执行；MSVC ASan 不支持 detect_leaks |
| ASan 运行时 | `clang_rt.asan_dynamic-x86_64.dll` 已链接并确认依赖 |

`P03_SANITIZE` 选项当前要求 GCC/Clang，因此 ASan 使用独立 MSVC flags 构建，未修改 CMakeLists 的生产语义。

## 6. 尚不能归因的成本

- 无 CPU cycles/instructions/IPC/cache、allocator call-stack 或锁竞争 profiling。
- 无 open-loop 吞吐、批处理、队列容量扫描、NUMA/亲和性实验。
- Runtime worker-only 执行、内部队列驻留、report-delivery 时间戳和 poll 间隔仍无直接测量点。
- Queue timeout 受 Windows 定时器粒度影响；未做 timeBeginPeriod 或其他 OS 的对照。
- 无真实交易所/CTP；无真实 JournalWriter、WebBridge 或四上下文运行时。
- 无 TSan/UBSan/LSan；无多合约/多账户；仅一台 Windows/MSVC 机器。
- P99.9 样本不足；组件代理不可相加。

## 7. M1C 应优先处理的风险

1. **关闭/异常传播**：`LocalAdapterSession` 析构中的 `catch(...)` 可能隐藏 worker 异常；M1C 必须先保证关闭、排空、join 和失败传播可观测，不能依赖析构吞异常。
2. **丢失区间身份**：补齐 `adapterIngressSeq`、首个丢失区间、来源会话/时间范围；当前关键收件箱故障语义不足以定位丢失边界。
3. **等待/超时语义**：Queue timeout 的 ~15.6 ms 平台量化会影响心跳、TTL、关闭和交错测试；测试必须显式考虑平台粒度，不能把 1 ms 当作实际 1 ms。
4. **Runtime 归因缺口**：worker-only 和 LocalAdapterSession 内部队列驻留未测；M1C 需要可审计的边界或时间戳，才能证明“owner 应用”与“worker 执行”分离。
5. **并发验证**：ASan 已过，但没有 TSan；M1C 的完整交错、Kill/DispatchGate 竞态、关闭/排空必须在 TSan 或等价工具下验证。
6. **状态复制/检查成本**：M1C 若增加复制、重算、快照或检查，可能显著放大 step 成本；改动必须用同条件数据复核，不能用组件相加替代。
7. **通道容量与消息字节预算**：当前只验证了槽位/操作数；M1C 需逐通道定义单消息字节预算、溢出故障和关键收件箱语义。
8. **外部身份与恢复边界**：LocalSim 的 `venue_reference` 未进入核心外部身份；M1D/M1F 前不能把本地回报当作外部执行事实。
9. **两上下文限制**：当前 runtime 只有 owner + worker；不能把本报告结果宣传为四上下文、Journal 或 WebBridge 验收。
10. **canonical/审计成本**：`canonical_state` 是外部审计成本，M1C/WebBridge 快照必须单独预算，不能进入核心热路径。

## 8. 结论与停止点

性能第三切片两批证据已统一核验：范围、单位、样本、环境身份、checksum 和负控均可追溯；Debug/Release 与独立 ASan 通过。现有数据足以支持局部成本归因和风险排序，但不足以证明生产端到端延迟、真实交易所行为或 M1C 并发正确性。

未提交、未 push。等待最终审查与提交授权。
