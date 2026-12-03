# CoreLoop 完整 step 分配计数：第二切片

日期：2026-12-03（Asia/Tokyo）。承接 [性能基线方案](PERFORMANCE_BASELINE_PLAN_2026-11-30.md) 和 [第一切片延迟基线](CORE_PATH_BASELINE_2026-12-02.md)。本轮只增加诊断、验证和证据，不修改 `src/`、`include/`、业务测试、V1.1 或 ADR，不实施性能优化，不扩展生产交易功能。

## 1. 本轮交付

| 文件 | 职责与隔离边界 |
|---|---|
| `diagnostics/allocation_meter.hpp/.cpp` | 当前线程、显式作用域内的可替换 C++ 分配/释放调用计数；全局替换定义仅链接到新的诊断可执行文件 |
| `diagnostics/allocation_meter_selftest.cpp` | `--self-test`，20 组计数器控制、70 次显式检查；不混入既有业务 CTest 注册表 |
| `diagnostics/core_allocation_probe.cpp` | 20 档完整 `CoreLoop::step` 的原始分配观察；不读时钟 |
| `scripts/check-core-allocation-probe.cjs` | 独立重算样本范围、检查业务状态；59 个数据负控及 23 个自检输出负控 |
| `scripts/capture-core-allocation.ps1` | 五个独立普通 Release 进程串行采集，保存源码、二进制、命令、真实退出码及原始输出；拒绝覆盖旧目录 |
| `CMakeLists.txt` | 仅增加独立目标 `p03_core_allocation_probe`，正常业务库、测试和原延迟程序均不链接计数器 |

原延迟程序及其脚本不改；上一轮已封存的原始数据不重跑冒充旧结果，也不把计数器开销混入纯延迟基线。生成的四个目标的 `build.make` 和 `flags.make` 均保存，采集器另检查普通目标未包含 `allocation_meter`。

## 2. 到底在数什么

Scope 在调用完整 `core.step(input, at)` 前启用，在完整返回后立即关闭。包含调用内部候选复制、业务应用、重算、不变量检查以及返回前的旧状态析构；不含 Core 构造、背景状态预置、事件构造、外部 oracle/canonical 比对和 JSON 输出。Core 本身在 Scope 结束后才析构。

每次调用保留六项无符号计数和 `overflow`：

- `allocation_calls`：成功的可替换 C++ 分配调用次数；数组、普通、对齐、nothrow 共八种入口。
- `allocated_bytes`：上述成功调用所请求的字节之和；零字节请求记 0，底层仍分配可用存储。
- `failed_calls`：最终以异常或空指针结束的分配调用次数；一次 handler 重试中的原始失败不是额外的终止失败。
- `aligned_calls`、`zero_size_calls`：成功调用的两个子集。
- `deallocation_calls`：Scope 内当前线程的非空释放调用；覆盖普通、数组、sized、对齐和对应 nothrow 形式，共十二种入口。
- `overflow`：饱和计数标志；普通业务样本必须为 false，终止分配失败必须为 0。

这些不是 `malloc/free` 调用数、存活堆、峰值内存、RSS、分配器元数据开销或所有线程的统计。不能用申请字节减去某项释放计数推断泄漏；Scope 可能释放 setup 申请的内存，也可能留下属于成功提交状态的新内存。编译器分配消除和标准库实现都会影响观察值，不能跨编译器照抄固定次数。

计数使用 TLS，无记账锁或记账分配；Scope 必须由构造线程关闭和析构，嵌套 Scope 被拒绝且不扰动外层。关闭计数的对照仍使用**同一个诊断替换分配器**，仅验证这些夹具的业务结果不因计数开关而变化；它不是“与原生分配器完全等价”的证明。

实现保留 handler 返回后重试和 nothrow 失败返回空指针的行为；自检 handler 的异常继承 `std::bad_alloc`。语义复核参考公开 C++ 工作草案的 [new_handler](https://eel.is/c++draft/new.handler) 和 [单对象分配/释放](https://eel.is/c++draft/new.delete.single) 条款；这些是复核资料，不是宣称完成标准库一致性认证或所有 C++20 实现验证。

## 3. 负载与正确性裁判

ReferenceMark、SubmitOrder、DuplicateTrade、RiskReject 各测 unfilled 背景订单 0/8/32/63，共 16 档；再加 filled 背景下的四档 ReferenceMark，共 20 档。unfilled 是本地 Created/未成交，不能说成柜台已确认 Working。DuplicateTrade 另有一笔已成交目标订单，所以背景 63 时实际订单总数为 64。

RiskReject 使用合约允许的数量 2 与配置 `max_order=1`，测试候选复制之后的风控拒绝，不是非法合约数量的准入快返。DuplicateTrade 预先应用同一经济成交身份，确认本次重复不再记账。每次从新 Core 和固定夹具开始，默认预热 5、记录 20 次。五个独立进程共 **2,000 次计数 step**，每档 100 个观察；预热和关闭计数的对照不计入该数字。

计数之外检查订单/成交/隔离数量、四桶/冻结、资金、held、目标单数量分区、净仓区间/gross、模式与风险标志、错误/应用/准入状态，以及关闭计数对照的 canonical 一致性。夹具沿用本地 `rb_FIXTURE`、固定交易日与整数模型预算，不是外部真实订单流，也不是生产运行负载。

## 4. 实际运行结果

五轮均 completed/exit0，采集器 15 个子进程全部退出 0，源码前后核验通过。每轮 20 档/400 个原始观察，逐轮通过状态/范围校验与 59 个内存变异负控。20 档在本次五轮中六项计数均一致；这只是给定夹具和工具链下的观察，不是所有输入的固定分配保证。

下表为**每次完整 step** 的观察，箭头表示背景规模从 0 到 63；filled 行的背景成交账本/仓位也随之增长。全部 20 档见 [汇总 JSON](../evidence-local/2026-12-03-allocation-capture-01/summary.json)。

| 路径 / 背景状态 | 成功分配次数：0 → 63 | 申请字节：0 → 63 |
|---|---:|---:|
| ReferenceMark / unfilled | 14 → 771 | 1,712 → 81,344 |
| ReferenceMark / filled | 14 → 1,149 | 1,712 → 117,024 |
| SubmitOrder / unfilled | 35 → 855 | 3,496 → 91,936 |
| DuplicateTrade / unfilled | 19 → 586 | 2,736 → 67,752 |
| RiskReject / unfilled | 8 → 576 | 1,320 → 66,336 |

所有普通样本的终止失败、对齐和零字节调用数均为 0，且无计数溢出；对齐/零字节/失败入口是否可计数由专用自检覆盖，不能从这些普通样本的 0 推断未实现相关计数。SubmitOrder 背景 63 时为 855 次分配、846 次释放；成功新状态存活在 Scope 之外，这个差值不能当泄漏证据。

结论仅为：完整 step 存在可观测且随夹具规模增长的动态分配；重复成交与配置风控拒绝也并非零分配路径。**本轮没有调用栈归因、CPU cycles/cache/IPC 数据、延迟或吞吐测量，不能把第一轮延迟全部归因于候选复制或某个容器，更不能宣称优化成功。**下一小步应分离候选复制、风险/资金重算与校验等来源，再决定是否有必要试验一个保持原子语义的小优化。

## 5. 回归、自检与证据

新构建 [Debug](../evidence-local/2026-12-03-allocation-debug-01/run-status.json) / [Release](../evidence-local/2026-12-03-allocation-release-01/run-status.json) 均 completed/exit0，各 CTest **345/345**、聚合 **345 例/0 失败/93,924 次检查**。两套 124 个输入文件的源码清单相同：`171b51f13f0f1ff304184cef178239e364c7f04419ca7fee19b17b58fa189e23`。原 40 个登记产物与当前源码/归档核验通过；新分配 EXE 不在旧 40 项里，由采集器及闭环清单单独记 SHA。

Release 分配 EXE SHA：`b961d21801aa604dd906b02f43dee8439a731100b7392e4a761a63e2af8c7482`。

Debug 和 Release 真实 `--self-test` 均通过 20 组/70 次检查，覆盖开关、八种分配入口、十二种释放入口、零字节、空指针释放、sized 参数、嵌套、重复 finish、析构关闭、双线程 TLS 隔离、直接 malloc 不计数、八种终止失败、handler 重试/抛出/nothrow 转换及饱和。失败注入只是计数器自检，不是完整业务系统 OOM 恢复测试。

另执行 Debug 小样本、原延迟目标小样本兼容检查、两套当前源码的 24 条限定契约/12 个证据负控，以及 12 个真实非法 probe CLI 调用（预期退出 2）和两个 checker 用法错误调用（预期退出 2）。[验证记录](../evidence-local/2026-12-03-allocation-verification-01/status.json) 共 26 个真实进程，退出码均符合预期。checker 的 59/23 个变异负控不是额外 CTest 用例，也不是实际内存故障注入次数。

采集器的 [两项真实拒绝测试](../evidence-local/2026-12-03-allocation-verification-01/capture-rejection-status.json) 验证：复用完成目录被拒绝，拒绝时其 42 个既有文件原字节不变；Debug 构建被拒绝且不创建采集目录。之后才新增汇总与封存文件。

原始输出：[第 1 轮](../evidence-local/2026-12-03-allocation-capture-01/repeat-01.stdout)、[第 2 轮](../evidence-local/2026-12-03-allocation-capture-01/repeat-02.stdout)、[第 3 轮](../evidence-local/2026-12-03-allocation-capture-01/repeat-03.stdout)、[第 4 轮](../evidence-local/2026-12-03-allocation-capture-01/repeat-04.stdout)、[第 5 轮](../evidence-local/2026-12-03-allocation-capture-01/repeat-05.stdout)。[采集状态](../evidence-local/2026-12-03-allocation-capture-01/capture-status.json)、[环境与编译配置](../evidence-local/2026-12-03-allocation-capture-01/provenance.json) 及各轮 `.stderr` 均保留。

封存入口：[闭环检查](../evidence-local/2026-12-03-allocation-verification-01/closure-2026-12-03.json)、[采集文件哈希](../evidence-local/2026-12-03-allocation-capture-01/checksums.sha256)、[验证文件哈希](../evidence-local/2026-12-03-allocation-verification-01/checksums.sha256)。先验证再封存；不向上一轮封存目录增加文件。

## 6. 环境、限制与未完成项

本轮为 Windows 11 build 26300、i7-14650HX（16 核/24 逻辑处理器）、16,873,545,728 字节 RAM；MSVC 19.44.35228.0、CMake 4.4.2、NMake、C++20、普通 Release。生成的选项含 `/O2 /Ob2 /DNDEBUG /MD /W4 /WX /permissive- /utf-8` 与 `/INCREMENTAL:NO`，Sanitizer 关闭。Node 校验使用已有 VS Code 内嵌运行时，`ELECTRON_RUN_AS_NODE` 仅设在子进程，不改 IDE 配置。未记录本轮电源方案、亲和掩码、运行时频率/温度、NUMA 和虚拟化状态；后台桌面负载不受控，不以旧轮快照填充本轮未知值。本轮没有以耗时为结果指标。

没有新增 ASan/UBSan/TSan/LSan 执行结果。12 月 1 日 MSVC ASan 是旧源码阶段的历史记录，不能作为新全局分配替换目标的 sanitizer 验证。本轮普通 Debug/Release 的成功不等于跨平台一致性或并发安全验收。

CPU profiling、模块级分配归因、队列/LocalRuntime 子链基线、完整吞吐和真实 Writer 均未在本切片完成；不将两个诊断切片称作整个性能方案完工。没有接 CTP/SimNow 或真实交易所，也未更改风险、业务原子性和单写者语义。

本轮工作及原始证据目前在本地；此前已推送 GitHub 的提交仍为 `448f2354c9b65d591f788def9f718f8bc693e4d9`。尚未再次提交或推送，不把本页误读为远端已发布的性能交付。未来发布时应按目标 Git blob 字节再次核对证据哈希。

## 7. 复现

在仓库根目录，用新的 run/output 名称执行；不能复用本文目录覆盖历史证据：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File project03/scripts/build-msvc.ps1 -RunName allocation-release-NEW -Configuration Release
powershell -NoProfile -ExecutionPolicy Bypass -File project03/scripts/capture-core-allocation.ps1 -BuildRun allocation-release-NEW -OutputName allocation-capture-NEW -NodeExecutable 'D:\Microsoft VS Code\Code.exe' -ElectronNode
```

若使用普通 Node，传实际 Node 路径并省略 `-ElectronNode`。独立运行新 EXE 的 `--self-test` 可检查计数器；普通模式 `--warmup 1..1000 --samples 1..1000` 输出完整原始 JSON，checker 分别接 `RAW_JSON_FILE` 或 `--self-test-input RAW_JSON_FILE`。正式采集只接受已完成完整回归的普通 Release，且应先结束其他构建/测试。

面试可据实介绍：先把完整业务原子调用的延迟与动态分配分开测；用独立目标、开关对照、线程隔离自检、原始数据和指纹约束结果；观察到规模相关成本之后才做归因，不以微基准替代生产链路证明。
