# PROJECT 03 工程恢复与现状审计

日期：2026-11-30（Asia/Tokyo）。范围：恢复、检查、重新验证和下一阶段规划；不修改业务源码，不宣布阶段验收，不开始后续实现。

## 1. 结论

当前工程可以从原状态继续开发，无须重建或重新实现已有模块。本次审计选定的 123 个文件与 2026-11-11 封存 ZIP 逐字节一致；11 月 30 日 MSVC Debug、Release 分别通过 342/342 CTest，聚合执行分别通过 342 例、28,988 次检查。MSVC ASan 聚合复跑同样通过。没有把中断运行、旧记录或未编译草稿算作新通过。

当前实际能力是：C++20 单写者业务内核、独立内存 LocalSim、同步报价/查询/回放实验、部分双上下文异步运行时、有界互斥队列和本地发送门闩。不是完整四上下文运行时，不具备真实持久化发送保证、完整事故恢复或独立在线 WebBridge；没有真实 CTP/SimNow 验证，也没有足够证据宣称完整低延迟交易链路已达标。

下一步顺序保持任务书要求：M1A 契约与证据收口 → 复核限定 M1B → 性能基线 → M1C 并发收口 → M1D 真正 Writer → M1E 独立桥接 → M1F 故障恢复；外部接入另受 SDK、账户、许可及能力证据约束。本报告不是对这些实现的授权。

## 2. 工作区、基线与封存差异

| 项目 | 实际核查结果 |
|---|---|
| 仓库根 | `D:\HFT Market Making & Execution Infrastructure`；业务源码在 `project03/` |
| 项目性质 | 买方做市与执行基础设施，C++20；不是旧股票撮合引擎，也不在旧撮合仓库中实施 |
| 分支 / HEAD | `main` / `30f7765bc296e6371f1a55674ac974afc72c2010` |
| Git 历史 | 仅两个封存后起点提交：`ed9ac37` 和 `30f7765`；不能将 67 轮文档解释为 67 个 Git 开发提交 |
| 审计前工作区 | 干净；没有待合并的业务修改。本次仅新增审计文档和隔离证据 |
| 正式设计 | [批准状态说明](../../handover_review/PROJECT03_CODEX_HANDOVER/04_ARCHITECTURE_BASELINE.md)、[V1.1 正文](architecture/V1.1-approved.md)、[ADR001–010](../../handover_review/PROJECT03_CODEX_HANDOVER/05_ADR_REGISTER.md)；全部保留 |
| 原 ZIP | `PROJECT03_FREEZE_2026-11-11.zip`，3,691,494,946 字节；未展开覆盖、未改写 |
| 整包 SHA-256 | `6faed74c9f68ec8869dbb7c8c04ecef8d468d82c40118d604c8b5f55152f3e4a`；本轮审计在 **11 月 25 日**实际重算匹配，11 月 30 日没有伪称再次重算 |
| 11 月 30 日源码比较 | 直接读取 ZIP 条目流：112 个 CMake/头文件/源码/测试/示例/diagnostics/scripts 文件 + V1.1 + 10 份 ADR，共 123 个；相同 123、变更 0、仅当前 0、仅封存 0 |
| 构建源码清单 SHA | `d791f2bfbb4ae09a67be514fb8a529ffcbf543d7c660300f7e0d535a3dacef74`，与封存一致；它是脚本定义的源码清单哈希，不是整个仓库哈希 |
| 第 68 轮草稿 | `include/p03/local_view_bridge.hpp`、`src/local_view_bridge.cpp` 已在封存 ZIP 内，当前字节相同；仍不在 CMake 中，无调用者和测试，并非封存后新增成果 |

原始依据：[ZIP 整包校验](../evidence-local/2026-11-25-resume-audit/freeze-zip-checksum.txt)、[123 文件逐项比较](../evidence-local/2026-11-30-resume-audit/freeze-source-delta.json)。后者保存两边哈希及范围，不能外推为对 ZIP 全部 91,078 个条目的本轮重新验证。

当前主要目录：`include/p03` / `src` 为业务与本地运行组件，`tests` 为具名测试，`examples` 为演示和导出，`diagnostics` 为三项微诊断，`scripts` 为构建/校验，`docs` 为设计与各轮记录；`demos/round02` 为离线页面；`handover_review`、`freeze-2026-11-11`、原 ZIP 和历史 evidence 为保留材料。

## 3. 实际架构与处理路径

```text
确定性实验：有序本地输入 → LocalQuoteRunner / StepHarness
                         → Strategy → Planner → CoreLoop::step
                         ↔ 独立 LocalSimVenue → 查询 / 轨迹 / 离线导出

异步本地运行（实际只有两个执行上下文）：
owner：LocalRuntimeRunner → CoreLoop（OMS / 预占 / 成交 / 四桶 / 资金）
          │ 已提交业务身份 → LocalAdapterSession → 授权/撤单/成交刺激队列
          │                                  ↓
          │                   async worker：gate → 独立 LocalSimVenue
          └── pump / retry ← 关键结果收件箱 ←─┘

尚未接通：真实 JournalWriter / durable ack → 发送资格
          BridgeIO → IPC → 独立 WebBridge → 浏览器
          文件恢复 / RecoveryCertificate / 显式合格复位
```

单写者没有变成“整个 API 可以任意多线程调用”。`LocalRuntimeRunner` 和会话检查 owner，worker 只拥有模拟对端；`CoreLoop::state()` 的 const 引用也不是可跨线程共享的稳定快照。CoreLoop 本身仍要求调用者遵守单拥有者约束。

市场模型仍为显式 `rb_FIXTURE` 等本地合约夹具；实际 RB 挂牌合约、交易日历、CTP 字段、查询覆盖和成交身份作用域未验证。不得拿旧撮合项目的行情、Benchmark 或“多品种”成果填入本项目。

## 4. 测试结果：历史、新执行、中断分别登记

| 日期 / 运行 | 实际结果 | 解释边界 |
|---|---|---|
| 历史参考模型 | 38 checks、5 个 Kill 插入位置、720 种证据排列 | 不是当前业务测试、真实 mutex/磁盘/SDK 验证；本轮未重跑该模型 |
| 历史 M1A 候选 | 85/85；原记录有 Debug/Release/ASan+UBSan，LSan 无有效结果 | 不是当前 342 例新执行，也没有用户正式验收记录 |
| 历史 M1B 限定门槛 | 278 例、28,304 次检查 | 限定 LocalSim profile 的本地工程证据，不等于生产或用户验收 |
| 11 月 11 日封存 | Debug/Release 各 342 例、28,988 次检查 | 作为历史比较基准，不能代替本轮重新构建 |
| 11 月 25 日本轮恢复验证 | 两套独立新构建 completed / exit 0，各 CTest 342/342、聚合 342/0/28,988 | 保留原目录；没有改记为 11 月 30 日执行 |
| 11 月 28 日尝试 | Debug/Release 仅 started；ASan 只有部分测试日志 | **中断 / 不完整**，没有最终通过证据；也不把它误报为已确认业务失败 |
| **11 月 30 日 Debug** | **completed / exit 0；CTest 342/342，7.61 s；聚合 342/0/28,988** | 使用仓库原 build-msvc.ps1，新目录构建，含演示、导出及三项诊断 |
| **11 月 30 日 Release** | **completed / exit 0；CTest 342/342，7.42 s；聚合 342/0/28,988** | 同上；CTest 总时间不是性能指标 |
| **11 月 30 日 MSVC ASan** | 原新构建 JUnit 342 例、0 失败/跳过；另直接复跑聚合 342/0/28,988 及两个 Demo，三个真实退出码均 0 | 手工 `/fsanitize=address /Zi`，RelWithDebInfo；**仅 ASan**，不是 UBSan/LSan/TSan。原长命令退出码未保留，未补造；新的直接复跑有独立状态文件 |
| Linux / UBSan / TSan | **本轮未执行 / 环境受阻** | 未发现可用 WSL 发行版，GNU/Clang 不在 PATH；MSVC 路线不替代这些检查 |

11 月 30 日工具链为 VS 17.14.37516.0、MSVC 19.44.35228.0、CMake 4.4.2；普通构建 NMake，ASan 构建 Ninja。ASan 的 65 条实际编译 FLAGS 全部带 address sanitizer，`P03_SANITIZE=OFF` 是因为仓库开关只接受 GNU/Clang 的 address+undefined，不能据该 OFF 值断言本次未启用手工 ASan。

另外执行了 8 条只读 Node 校验（Debug/Release 各 4 条），全部 exit 0：源码及 UI seal、每套 40 个产物哈希；每套 12 个证据负控；core 3000 step 和 state 800 step 样本及 4+3 个负控；funds 4000 calls 及 4 个负控。未运行会覆写历史测试矩阵的 `report-m1a.cjs`。

封存定义的 14 份确定性功能输出，在本轮 Debug/Release、ZIP 内封存 Debug/Release、ZIP 内第 67 轮 Debug/Release 六套之间全部逐字节一致；另外两个 Demo 日志也一致。共 96 个实际 SHA 与对应 run-status 记录全部匹配。Benchmark 计时、二进制和测试耗时日志不参与这个相等性结论。

原始入口：[Debug 状态](../evidence-local/2026-11-30-resume-debug-01/run-status.json)、[Release 状态](../evidence-local/2026-11-30-resume-release-01/run-status.json)、[校验退出码](../evidence-local/2026-11-30-resume-audit/validator-exit-codes.json)、[ASan 直接复跑](../evidence-local/2026-11-30-resume-audit/asan-direct-recheck-status.json)、[六套输出比较](../evidence-local/2026-11-30-resume-audit/deterministic-output-comparison.json)。

交接包原 `verify_handover.py` 未执行：机器仅有不可用 Python WindowsApps 别名，而且该脚本默认会覆写历史 `INTEGRITY_CHECK_RESULTS`。本次没有为凑“通过”改写原结果。另用只读 PowerShell 核对交接包清单：194/194 文件大小及 SHA-256 匹配、17/17 来源原件匹配，缺失/未列/重复均 0，5 个自引用排除输出均存在且非空。此为[清单子集证据](../evidence-local/2026-11-30-resume-audit/handover-inventory-check.json)，不能冒充原工具的完整 CRC/XML/链接/模型检查。[环境与工具可用性](../evidence-local/2026-11-30-resume-audit/toolchain-availability.txt)。

## 5. 18 模块矩阵

“已测试”仅指表内范围被当前 342 例及相应导出覆盖，不表示模块所有正式契约已完成。下表各模块均**未取得真实外部环境验证、未找到正式用户验收记录**；本地独立模拟对端不是“外部验证”。架构与 ADR 的正式批准单独成立，不等于模块验收。

路径均相对 `project03/`；PositionBook 在源码中的实际名称为 `PositionLedger`。

| 模块 | 源码位置 / 职责 | 已实现程度 | 已测试证据与剩余问题 |
|---|---|---|---|
| 1 类型/身份 | `include/p03/types.hpp`、`src/types.cpp`、`reference_data.cpp`；整数金额/tick/手、强 ID、作用域、日历 | 本地业务实现 | `types_tests.cpp`、`identity_tests.cpp`、`strategy_identity_tests.cpp`、`client_order_tests.cpp`；真实合约/日历和厂商身份映射仍缺 |
| 2 OMS | `oms.hpp` / `oms.cpp`；执行、撤单、一致性及 B/R/E/F/H/P/L/V/X | 业务证据已实现；发送维度仍固定 NotImplemented | `oms_tests.cpp` 的 O01–O09、720 排列、终态迟到/矛盾；不是完整网关发送生命周期 |
| 3 ExecutionLedger | `ledger.hpp` / `ledger.cpp`；经济成交键、正常/异常账本共享去重 | 本地实现 | OMS/core/input_transaction/admission 测试覆盖同键重复、异内容、超量整笔 X、失败不留 ghost；CTP TradeID 作用域未验证 |
| 4 PositionBook | `positions.hpp` / `positions.cpp` 的 PositionLedger；anchor、四桶与冻结 | 本地实现及跨日阻断 | `types_tests.cpp`、`core_tests.cpp` 的 P01–P03/六开平/冻结竞争/亏缺；未实现新日完整换锚恢复，外部观察不直接覆盖桶 |
| 5 RiskEngine | `risk.hpp` / `risk.cpp`、`core.cpp`；最坏区间、gross、可平、自成交、资金/速率/会话门禁和原子预占 | 本地保守模型 | `core_tests.cpp`、`admission_tests.cpp` 的 [1,5]、反向不对冲、原子失败与大账本回归；非真实柜台完整风控或多账户聚合 |
| 6 FundsLedger | `funds.hpp` / `funds.cpp`；Li/Ci、唯一覆盖、费用、双预算 | 本地实现，真实外部配置仍阻断 | `funds_tests.cpp` 的 P04–P06、覆盖迁移/不复制/失败原子性；仅 FIXTURE_UNIT 模型，非真实权益/保证金/结算 |
| 7 QuoteStrategy | `quote_strategy.hpp` / `quote_strategy.cpp`；有限档位被动目标、来源/年龄/库存抑制 | 简化本地策略 | `quote_strategy_tests.cpp`、`runtime_quote_tests.cpp`；不直接发单，非收益策略；withdraw 不是撤单成功 |
| 8 OrderPlanner | `order_planner.hpp` / `order_planner.cpp`；比较目标、先撤后建、今昨路由 | 本地实现 | `planner_tests.cpp` 覆盖待撤占槽、MissingTrades、手数裁剪、资金不能旁路；两侧计划不等于两笔订单整体原子提交 |
| 9 LocalSim | `local_sim.hpp` / `local_sim.cpp`；独立订单/成交/仓位/预算/revision | 同进程内存对端 | `local_sim_tests.cpp`、`local_delivery_tests.cpp`；不读取 Core 账本当唯一裁判；全进程退出后对端也丢失，非真实交易所/CTP |
| 10 查询/回放 | `local_query_review.cpp`、`local_quote_replay.cpp`、`local_quote_runner.cpp`；校验 detached 查询、补投逐笔/精确撤单终态、重执行轨迹比对 | 限定本地实现 | `local_query_tests.cpp`、`local_replay_tests.cpp`、`local_runner_tests.cpp`；不清 Kill、不覆盖仓位；不是文件 Journal 恢复或 RecoveryCertificate |
| 11 Queue | `bounded_queue.hpp`、`work_signal.hpp`、`local_critical_inbox.hpp`；固定槽 FIFO、CV 唤醒、关键满队列关门 | 真实有界互斥队列 | `bounded_queue_tests.cpp`、`work_signal_tests.cpp`；真实线程、多生产者、关闭唤醒与排空；消息堆内存仍需逐通道限长，非零分配/无锁 |
| 12 DispatchGate | `local_dispatch_gate.hpp`、`dispatch_facts.hpp`；同锁 claim/commit/close、epoch、心跳、loss | 真实局部门闩，显式 local-memory profile | `local_gate_tests.cpp` 的五种交错、barrier 真线程、心跳边界/旧许可；无真实 durable ack、恢复证书或 reopen，不是 SDK 完整发送门槛 |
| 13 AdapterExecutor | `local_adapter_session.hpp` / `.cpp`；独立 worker、授权/撤单/成交刺激、报告保留与重试 | LocalSim 部分实现 | `local_adapter_tests.cpp`：身份交接、Kill 后成交/撤单、失败保留、溢出停领、owner 租约；无真实 SDK、完整节流和完整关闭故障矩阵 |
| 14 LocalRuntimeRunner | `local_runtime_runner.hpp` / `.cpp`；拥有 Core/会话、指令统一入口、预算 pump、行情策略接入 | **两个**执行上下文 | `local_runtime_tests.cpp`、`runtime_quote_tests.cpp`、`runtime_fault_tests.cpp`；非四上下文持续服务、非跨线程只读快照；Writer/BridgeIO 未接 |
| 15 JournalWriter | `journal_facts.hpp`；身份、批次/前缀/确认值形状 | **仅值契约，无文件 Writer** | `journal_fact_tests.cpp` 只验证形状；无短写、fsync、连续批次索引、Poisoned 恢复、持久化发送测试。FutureOperation::JournalAppend 仍 NI |
| 16 Recovery | `recovery_facts.hpp`、`order_command_facts.hpp`；覆盖/恢复代次值描述及上述查询补投 | **部分类型/本地核对，不是恢复引擎** | `lifecycle_fact_tests.cpp` 与本地查询测试；无已落盘证书、IngressFence、Crash 扫描恢复与合格复位；RestoreSnapshot/Reactivate 未实现 |
| 17 WebBridge | `demos/round02` 离线页；两份 `local_view_bridge` 草稿 | 离线展示已存在；**正式桥接未实现** | 离线导出与 seal 可校验；草稿未编译/未测试。没有 BridgeIO/IPC/独立进程/线上控制链，不能算运行时第三上下文 |
| 18 FaultLab | `local_delivery.*`、LocalQuoteRunner 注入输入、测试 seams | 分散的局部故障能力 | `local_delivery_tests.cpp`、`local_runner_tests.cpp`、`runtime_fault_tests.cpp` 及队列/门闩测试；没有完整 CaseCatalog/Scheduler/Reporter，也无完整四事故与恢复验收 |

特别注意：`CoreLoop::capability(FutureOperation)` 保留旧的保守入口，不能只因它对 LocalSimulator/ThreadRuntime 返回 NI 就断言整个仓库不存在独立的 LocalSim/runtime 类；同样，存在值类型或草稿也不能反推生产功能已接通。

## 6. 当前重要差距与影响

### 6.1 并发与生命周期

- V1.1 §5/ADR003 要求四项应用职责，目前只有 owner + `std::async` adapter worker。Writer 和 BridgeIO 的装配、各通道预算、公平调度与整体验收仍缺；不以空线程凑数量。
- 已有真实 mutex/barrier/队列测试，不是“完全没有并发”；但没有本轮 TSan，局部交错不能证明全运行时无数据竞争。
- 关键收件箱失败会同步关 gate、提高 lossGeneration，排空不重开；但 `LocalAdapterOutcome` / `LocalCriticalInbox` 没有完整的 adapterIngressSeq、首个丢失区间/源会话/时间范围。与 §12.6 的丢失定位及证书栅栏要求仍有差距，只能停领，不能证明恢复资格。
- `src/local_adapter_session.cpp` 析构中的 `catch (...) {}` 会在调用者没有先显式 `finish()` 时吞掉 worker 异常；`finish()` 则会关门并传播。无证据表明已发生经济事实丢失，但关闭错误可观测性不足，需列入 M1C 专项；不能从“析构 join 了”推导完整成功关闭。
- 心跳在领取/承诺/拥有者推进检查，snapshot 本身不推进过期；不是独立看门狗，也不能中断已承诺或阻塞的外部调用。

### 6.2 持久化、恢复及安全契约

- `local_adapter_session.cpp` 显式使用 `local.adapter.memory` 前缀。门闩会比较前缀身份和范围，但内存常量没有磁盘耐久性；不能用它兑现 ADR006。
- 缺真正 TxBatch 编码/完整尾标/校验/短写循环/同步/累计确认/失败 Writer 隔离。J01–J07 的模型或值测试不是实际文件测试。
- 缺统一文件输入流、禁外发文件 ReplayRunner、连续前缀恢复、持久化 RecoveryCertificate、证书后状态失效与 gate 原子复位。现有缺成交查询补齐不能替代这些。
- ADR008 限定的 EmergencyCancel 尚未形成日志失败下真实端到端路径；不能把普通本地撤单通道宣传为已满足它。只能对可靠定位的已有订单减险，不能新增、增量改单、自动平仓或复位开仓。
- 同进程 LocalSim 不证明外部对端存活下的进程强杀恢复。完整快照是后续增强，不应倒过来当成当前 M1D 必须重写整个项目的理由。

### 6.3 事务正确性与性能成本

`src/core.cpp` 的 step 先准入，再分配命令/业务序号，然后完整复制 `CoreState`，在候选上应用、重算和检查不变量，最终 noexcept swap。业务订单、冻结、成交索引及业务 ID 候选失败不半提交；但 ingress/业务处理序、command ID、last_time 等尝试元数据不都在候选中，**不能写成“失败后一切元数据完全回滚”**。异常还可能主动进入保守停报状态。

实际成本包括：复制 orders/client index/成交与资金 map/观察/字符串；risk resources 临时 vector/map；资金资源替换；invariant 重建仓位和正常成交统计；部分路径内部重算再做外层重算；成功 swap 后旧状态析构也在 step 返回前。有效重复输入及部分风险拒绝也可能先复制。容量上限不是预分配或恒定堆占用保证。

LocalSim 也采用候选复制；LocalReportDelivery/收件箱捕获有拷贝；Runner 的 trace、canonical 和 peer 快照为诊断带来额外成本。这些是需要测量的候选热点，不是本轮已经证明的主瓶颈。不得为了减拷贝破坏原子预占、幂等或故障证据。

### 6.4 文档与证据状态漂移

原 `project03/README.md`、交接包 ADR 的“实施状态”、`M1A_CURRENT_GAPS.md` 和 `demos/round02/README.md` 有早期时间语境；页面 README 仍提 86 例。`M1C_ACCEPTANCE.md` 也保留多轮递增记录。当前按真实源码、新测试和封存报告分层判断，不改写这些历史材料来掩盖演进。

构建 run-status 的 `component_scope=m1b-local-replay-slice3` 是历史脚本字段，不代表当前完整运行时只到 slice3，也不代表 M1B 已正式验收。后续可在获准的文档/证据维护任务里增加最新入口；本轮用本报告说明歧义。

## 7. 性能基础设施评估

| 已有诊断 | 实际测量 | 能证明 / 不能证明 |
|---|---|---|
| `core_step_benchmark.cpp` | 6 类固定场景 step；50 轮预热、500 轮测量，共 3000 step | 包含 step 内复制/分配/校验；排除构造及外部检查；有 timer 对读、原始样本、min/P50/P99/max，不是完整吞吐或端到端 |
| `core_state_benchmark.cpp` | working/filled × 0/8/32/63 状态，每档预热 20、测量 100，共 800 step | 测 ReferenceMark 随状态规模变化；不是同规模 Submit/Trade 延迟 |
| `funds_view_benchmark.cpp` | 0/8/32/64 资源，预热 50 paired、测量 500 paired，共 4000 calls | 当前实现与 nested reference 交替先后计时、逐字段相等；历史 optimized 字段不意味着本轮新做优化 |

三者均为真实微诊断，不能说“没有任何 Benchmark”。但缺 P95/P99.9、正式吞吐/open-loop、分配次数/字节、cycles/instructions/IPC/cache miss、热点、queue wait/depth、锁竞争和完整 t0–t7。单档 100/500 个样本也不足以可靠陈述 P99.9。

本轮 Debug/Release/ASan 构建及诊断执行重叠，不能将这些计时作为正式性能基线或优化对比。11 月 30 日查询到 i7-14650HX、16 核/24 线程、Windows 11 build 26300、约 16.9 GB 物理内存、当前 Balanced；这些是查询时状态，不倒推为执行时电源、频率、温度或亲和记录。没有声称绑核。时钟输出 ns 单位不等于具有 1 ns 有效精度，更不等于纳秒级整机性能。

完整测点、负载、样本及交付门槛见 [性能基线建设方案](PERFORMANCE_BASELINE_PLAN_2026-11-30.md)。本轮没有新增 Benchmark 业务代码或优化代码，也没有给出没有依据的绝对延迟目标。

## 8. 未通过 / 未完成 / 无法验证

- 本轮成功完成的新测试未发现业务用例失败；这不是“项目全部契约通过”或没有缺陷的证明。
- 11 月 28 日三个运行不完整，保留而不计通过。
- Linux/UBSan/TSan、原 Python 交接工具未执行；原因和替代校验范围如上，LSan 不作通过结论。
- 未测试完整四上下文、真实 Writer/磁盘故障/进程恢复、独立 WebBridge、完整 FaultLab、24 小时长稳及真实 CTP/SimNow。
- 无真实账户、现行 SDK/ABI、查询水位/覆盖、交易所行情能力证明；本轮没有下载 SDK、申请凭据或连接交易环境。
- 没有正式 M1A 用户验收记录；不得自行宣布 M1A/M1C 等阶段 Accepted。

## 9. 交付及停止点

交付本报告（含封存差异、18 模块矩阵、测试、并发/持久化/性能差距）、[Benchmark 方案](PERFORMANCE_BASELINE_PLAN_2026-11-30.md) 和 [下一阶段实施任务书](NEXT_IMPLEMENTATION_TASK_2026-11-30.md)。证据导航见 [本轮原始证据说明](../evidence-local/2026-11-30-resume-audit/README.md)。

业务代码、CMake、测试代码、正式架构、ADRs、原件和历史证据未修改；没有提交或推送。新 evidence 位于本地隔离目录，**本地存在不等于已发布到仓库**。本次审计到此停止，保留全部材料，等待下一项明确实施任务。
