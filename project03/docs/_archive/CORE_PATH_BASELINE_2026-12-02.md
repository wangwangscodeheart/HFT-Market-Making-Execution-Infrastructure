# CoreLoop 完整 step 分路径基线：第一切片

日期：2026-12-02（Asia/Tokyo）。承接 [性能基线方案](PERFORMANCE_BASELINE_PLAN_2026-11-30.md)，只建设测量与证据，不优化业务核心，不改变 V1.1 / ADR，也不把局部成绩称作完整交易链路性能。

测量与构建均为 12 月 2 日实际执行；最终复核和证据封存于 12 月 3 日完成，不将历史结果改记为当天重跑。

## 1. 先发布，再继续开发

按用户指令，先将此前恢复审计、契约测试及文本证据推到 GitHub：`448f2354c9b65d591f788def9f718f8bc693e4d9`。远端 main 已逐项核对；197 份提交内的证据字节匹配发布清单，115 个此前测试源码输入未变。发布内容及二进制不随包上传的限制见 [发布说明](PUBLISHED_EVIDENCE_2026-12-01.md)。

本页以下是推送完成后新增的工作，不能误认为已包含在上述提交中。

## 2. 本轮增量

| 文件 | 实际职责 |
|---|---|
| `diagnostics/core_path_benchmark.cpp` | 独立可执行文件，测量完整 CoreLoop::step 的 40 个固定场景/规模组合 |
| `scripts/check-core-path-benchmark.cjs` | 只读核验原始样本、统计和业务状态，执行 50 个内存负控 |
| `scripts/capture-core-path-baseline.ps1` | 五个独立 Release 进程串行采集，保存真实退出码、环境、源码/二进制指纹和原始输出；拒绝覆盖旧目录 |
| `CMakeLists.txt` | 仅增加 p03_core_path_benchmark 目标及对既有 p03_core 的链接 |

`src/`、`include/` 和既有业务测试未修改；三个旧 diagnostics 及其格式保留。没有添加新线程、锁自由队列、对象池、网关或 Writer。

## 3. 测量边界

计时区间是调用前的 steady_clock 到 `core.step(...)` 完整返回之后，包含准入/分支、候选状态复制、内部动态分配、业务应用、重算、不变量和返回前旧状态析构。计时之外是 Core 构造、背景状态预置、事件 payload 构造、独立 oracle/canonical 比对、统计排序和 JSON 输出。

每个样本都从新 Core 和相同夹具状态开始。这是 **closed-loop fresh-fixture 微基准**，不是持续服务的 open-loop 压测，不含排队、行情接入、策略、网络、Journal 落盘等待，也不测执行器往返。准备过程会影响缓存/分配器环境，不能外推为任意线上负载的稳态分布。

| 路径 | 准备与实际计时事件 |
|---|---|
| ReferenceMark | 在指定背景状态中应用有效参考价 |
| SubmitOrder | 在背景订单之外提交一笔合法买开一手订单 |
| WorkingReport | 为专用目标单应用可信本地接受证据 |
| UniqueTrade | 目标单一手唯一成交，订单风险转入持仓 |
| DuplicateTrade | 目标单已成交后重复同一经济身份，不再次记账 |
| RequestCancel | 对目标单建立撤单动作，不释放可能成交余量 |
| ExactCancelTerminal | 对目标单应用 Canceled/F=0，按精确终止证据释放 |
| RiskReject | 合约允许数量 2，配置 max_order=1；测候选复制后、apply 内的限额拒绝，而非非法数量的准入快速拒绝 |
| InvalidEvidence | 已知目标单的可信来源累计量为 -1；保留隔离、停止新增风险，不虚构成交 |

九类路径各测背景订单 0/8/32/63，共 36 档；再加 filled 背景下四档 ReferenceMark，共 40 档。`background_orders` 不总等于计时前订单总数：六类带专用目标单的路径还要加一，最多 64 个订单。`unfilled` 背景由本地 Submit 建立，尚处 Created/未成交，不冒充柜台已接受订单。filled 背景含相应数量的唯一成交与持仓。

默认每档预热 20、记录 200 个 step，单进程记录 8,000 个 step；另记录 500 对时钟读取，不作常量扣减。源码始终以本地 `rb_FIXTURE`、固定交易日和整数模型预算运行，不是真实市场订单流。

## 4. 正确性与回归

计时外的独立检查覆盖前后订单/成交/隔离数量、四桶/冻结、资金、可能成交占用、净仓区间/gross、目标单数量分区、错误/应用状态与输入准入，以及相同 fresh fixture 的 canonical 一致性。检查使用异常/显式判断，在 Release 下仍生效，不依赖被 NDEBUG 关闭的 assert。

校验脚本从原始样本重新计算 min/P50/P95/P99/P99.9/max 的 nearest-rank，检查 40 档完整且唯一、业务状态与配置正确。50 个负控覆盖缺样本、非法数值、伪造分位、错误资金/状态、缺档、改变计时边界、把局部测量冒充网关/日志、虚假 P99.9 支持等。

最终构建目录为 `2026-12-02-path-debug-02` 和 `2026-12-02-path-release-02`：均 completed/exit0、CTest 345/345、聚合 345 例/93,924 次检查，分别有原 40 个产物哈希；新的测量 EXE 不在旧 40 项中，另由采集器单独保存 SHA。CTest 总时间不是性能成绩。

最终源码清单 SHA：`d766d12c8ed7608b67c14e1bf9cd1e9bc7c54ca9ac6d0d0f22e0db8c21b66112`。最终 Debug 真实输出通过 40 档小样本校验及 50 负控，10 个真实非法 CLI 调用返回预期 2；两套当前源码的契约与证据门闩也重新核验。原始退出码见 [verification-02](../evidence-local/2026-12-02-path-verification-02/status.json)。

另有两项采集器真实拒绝测试：复用已完成目录返回非零且原 56 个文件字节不变；传 Debug 构建返回非零且未创建采集目录。见 [拒绝测试记录](../evidence-local/2026-12-02-path-verification-02/capture-rejection-status.json)。

这轮没有新增 ASan/UBSan/TSan/LSan 执行结果。12 月 1 日 MSVC ASan 是历史证据，不能改记成新测量目标的 Sanitizer 验证。

## 5. 原始数据与结果

五个独立 Release 进程已串行完成，全部 exit0，每轮 40 档 / 8,000 个 step，共 **40,000 个计时 step**；预热另计，另有 2,500 对时钟读取。每轮真实输出均通过 50 个负控及分位/业务状态校验。采集器 completed/exit0，20 个过程记录均退出 0，源码前后核验通过，新 EXE SHA 为 `825e01f6d93044ca558cc7ad88aa71c016914520d40b3840d91134c6203401a8`。

原始数据：[capture-status](../evidence-local/2026-12-02-path-baseline-02/capture-status.json)、[五轮摘要及全部 40 档](../evidence-local/2026-12-02-path-baseline-02/summary.json)、[运行 1](../evidence-local/2026-12-02-path-baseline-02/repeat-01.stdout)、[运行 2](../evidence-local/2026-12-02-path-baseline-02/repeat-02.stdout)、[运行 3](../evidence-local/2026-12-02-path-baseline-02/repeat-03.stdout)、[运行 4](../evidence-local/2026-12-02-path-baseline-02/repeat-04.stdout)、[运行 5](../evidence-local/2026-12-02-path-baseline-02/repeat-05.stdout)。stdout 文件内容为原始 JSON，不是截取日志。

以下单位为微秒，数值来自各轮原始 JSON 的纳秒统计除以 1,000。P50/P99 列是**各轮分位数的最小–最大范围**，不是合并样本后的分位数；最坏值为该档五轮最大单样本。

| 路径 / 背景 | 背景单数 | 五轮 P50 范围 μs | 五轮 P99 范围 μs | 最坏观察 μs |
|---|---:|---:|---:|---:|
| ReferenceMark / unfilled | 0 | 0.8–4.6 | 0.9–5.8 | 86.5 |
| ReferenceMark / unfilled | 63 | 50.9–289.0 | 73.8–2,854.1 | 4,924.1 |
| ReferenceMark / filled | 63 | 411.6–416.4 | 675.8–965.6 | 2,508.6 |
| SubmitOrder / unfilled | 63 | 57.5–338.1 | 87.6–787.9 | 3,988.8 |
| UniqueTrade / unfilled | 63 | 75.5–296.2 | 120.1–1,098.8 | 1,640.1 |
| DuplicateTrade / unfilled | 63 | 134.4–139.5 | 274.1–395.0 | 2,198.4 |
| RiskReject / unfilled | 63 | 127.2–132.6 | 174.7–692.8 | 3,181.8 |

轮间波动很大，尾部已有毫秒级观察；连空背景 ReferenceMark 在不同阶段也存在明显差异。这组桌面数据可用于建立测量边界和提出规模成本假设，**不能作为稳定 SLO、生产延迟或优化收益证明**。规模增加时的复制/分配/重算/不变量开销值得继续分离测量，但当前不能把全部差异归因于某一个容器或候选复制。固定场景顺序、缓存/分配器状态、频率及系统调度均未被完全隔离。

## 6. 环境与统计限制

已记录的环境为 i7-14650HX、16 核/24 线程、Windows 11 build 26300、16,873,545,728 字节物理内存。采集前、每轮前、采集后分别保存电源输出；未设置亲和，实际进程掩码另存。频率、睿频、温度和 NUMA 拓扑未记录，其他桌面负载未受控。HypervisorPresent 的布尔观察不单独证明运行在传统虚拟机中。

普通 Release 与 Debug/构建测试分开；源清单、二进制 SHA、实际命令与退出码、生成的目标/core flags.make、编译器元数据、编译/链接配置及 Git dirty 状态都保留。实际编译器为 MSVC 19.44.35228.0，目标与 core 的选项含 `/O2 /Ob2 /DNDEBUG`、C++20、`/MD /W4 /WX /permissive- /utf-8`，未启用 Sanitizer；生成的 NMake build.make 另保存真实链接规则（含 `/INCREMENTAL:NO`），不是假设存在 link.txt。当前 Node 核验使用已有 VS Code 内嵌 24.22.1，ELECTRON_RUN_AS_NODE 只设置给子进程，不改用户 IDE 或全局设置。

七次电源查询的 GUID 均为 `381b4222-f694-41f0-9685-ff5bb260df2e`（平衡），原始 CP936 字节不转码保存。五个 Benchmark 进程观察掩码均为 `16777215`，采集器没有绑核；这些快照不证明全程频率固定或机器完全空闲。

每轮每档只有 200 个样本，五轮每档合计 1,000 个观察；**不支持可信 P99.9 结论**。输出中的 p999_ns 仅为可复查的秩值，所有 p999_supported 均强制为 false。纳秒是输出单位，steady_clock::period 不是实测有效精度，不能据此声称纳秒级完整系统。报告不汇总多个阶段 P99，也不由延迟倒推出吞吐。

## 7. 保留的失败尝试

最初两套 `*-01` 构建通过了回归，但随后采集在写 provenance 前遇到 Windows PowerShell 5 的元数据问题：Get-Content 的字符串带 PSDrive/PSProvider 等 ETS 属性，深度 JSON 序列化遍历了 Provider 图。该次没有启动 Benchmark，性能样本为 0。

确认命令行后仅停止本任务的采集进程；原文件不删改，另存 [interrupted-status.json](../evidence-local/2026-12-02-path-baseline-01/interrupted-status.json)。修复是使用 File.ReadAllLines 的纯 .NET 字符串，不改 C++ 业务。元数据回归 smoke 已确认没有 Provider 属性、能及时输出；之后采用全新 `*-02` 构建和新采集目录，避免把旧源码清单套到新脚本上。

## 8. 复现

仓库根 PowerShell，使用新名字，先完成 Release 全套构建，再在没有构建/测试进程运行时采集。普通 Node 可不传 ElectronNode；以下路径是本机已验证的备用运行时示例，并非项目依赖指定版本的 VS Code。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File project03/scripts/build-msvc.ps1 -RunName NEW-PATH-RELEASE -Configuration Release
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
powershell.exe -NoProfile -ExecutionPolicy Bypass -File project03/scripts/capture-core-path-baseline.ps1 -BuildRun NEW-PATH-RELEASE -OutputName NEW-PATH-CAPTURE -NodeExecutable 'D:\Microsoft VS Code\Code.exe' -ElectronNode -Repeats 5 -Warmup 20 -Samples 200
if ($LASTEXITCODE -ne 0) { throw 'Capture failed; preserve failure evidence' }
```

拒绝复用采集目录、非 Release、不完整构建和已知 Sanitizer 配置；采集前后重新验证当前源码与旧产物，并核对新 EXE 哈希。不自动改变电源、绑核、终止用户任务或伪装完全隔离。

## 9. 尚未完成

这是性能工程的第一个切片，不是整份方案完成。分配次数/字节、CPU cycles/instructions/IPC/cache miss、独立 OMS/Ledger/Position/Risk/Planner、队列等待/水位、本地往返、open-loop 吞吐和真实 Journal/t0–t7 仍需后续测点与证据。当前只形成可复现的完整 step 分路径/规模观察，不宣称优化收益，不作 SLO 承诺。

新数据与验证各有顶层 [采集校验清单](../evidence-local/2026-12-02-path-baseline-02/checksums.sha256) / [验证校验清单](../evidence-local/2026-12-02-path-verification-02/checksums.sha256)，不冒充覆盖整个构建树。未来发布这些原始文件时还需保持原始字节规则并核验 Git 对象，不能对带哈希的日志自动转换换行。
