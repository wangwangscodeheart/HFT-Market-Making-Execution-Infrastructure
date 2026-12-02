# M1A 契约追踪与限定 M1B 证据复核

日期：2026-12-01（Asia/Tokyo）。承接 [恢复审计](ENGINEERING_RECOVERY_AUDIT_2026-11-30.md) 和 [下一阶段任务书第一工作包](NEXT_IMPLEMENTATION_TASK_2026-11-30.md)。本轮仅补测试、只读证据核验和当前入口说明；没有修改业务内核、运行时、CMake、正式架构或 ADR，没有启动 Writer/WebBridge/完整恢复实现。

## 1. 实际结果

| 全新运行 | CTest | 聚合执行 | 完成状态 |
|---|---|---|---|
| `2026-12-01-contract-debug-01` | 345/345，7.78 s | 345 例，93,924 次检查，0 失败 | completed，exit 0；40 个构建产物哈希核验 |
| `2026-12-01-contract-release-01` | 345/345，5.26 s | 同上 | completed，exit 0；40 个构建产物哈希核验 |
| 独立 `asan-v2-build`，MSVC RelWithDebInfo | 345/345，15.96 s | 同上；两个 Demo 也成功 | 整条配置/构建/测试/Demo 命令真实 exit 0，源码前后未变 |

ASan 使用手工 `/fsanitize=address /Zi`，65 条实际编译 FLAGS 均带 address sanitizer。`P03_SANITIZE=OFF` 是因为原开关为 GNU/Clang 的 address+undefined；本次只声称 **MSVC ASan**，不声称 UBSan、LSan 或 TSan。Windows 工具链仍为 VS 17.14 / MSVC 19.44.35228.0；没有新增 Linux 测试。

首次 ASan 启动因辅助脚本的非 ASCII 工具路径编码失败，尚未配置/编译。保留 `run-asan.ps1`、初始源码清单及 [失败状态](../evidence-local/2026-12-01-contract-gate/asan-attempt-01-status.json)，没有把该次计为通过。后用 UTF-8 解码的 vswhere 查询结果启动，另建 v2 目录，完整成功状态见 [asan-v2-status.json](../evidence-local/2026-12-01-contract-gate/asan-v2-status.json)。这不是业务测试失败或 Sanitizer 发现。

新源码清单 SHA-256：`613453608eba42ce1fdaa91be698b70d945fdd8cc32d7db2d2d004086250280c`。它与 11 月 30 日清单不同是预期的：本轮修改了 OMS 测试，并新增三个 scripts 文件；**旧构建不能冒充修改后源码的当前结果**。

14 份既有功能输出 + 2 份 Demo 日志，在新 Debug、新 Release 和 11 月 30 日历史 Release 三套中逐字节一致，48 个实际 SHA 与各 run-status 对应记录匹配。此比较排除测试检查数、二进制和诊断计时；原始 [比较结果](../evidence-local/2026-12-01-contract-gate/functional-output-comparison.json)。历史运行只用于功能输出比较，不作为当前源码测试证据。

## 2. 补了什么测试，为什么

仅修改 [tests/oms_tests.cpp](../tests/oms_tests.cpp)，没有借机改变真实业务行为。

| 补强点 | 真实类与断言 | 本轮结果 |
|---|---|---|
| O02 原有 720 排列 | 保留三笔唯一一手成交、累计 1/2、Filled=3 的全部排列；新增固定 Q=3 的 16 格独立数量分区表，逐步比对 B/R、H/P/L/V、四桶/冻结、账本数、净仓区间/gross、资金从订单到持仓迁移、无隔离与 Ready | 原具名用例通过，88,561 次检查；不再只看总量和最终状态 |
| `O04_F_less_than_R_without_booked_trade_preserves_suspense_and_halts` | B=0、R=2 后给 F=1；保留 H=2/P=1，资金不释放，无虚构成交/仓位，冲突隔离并拒绝新单 | 29 次检查通过 |
| `O04_late_trade_after_NotSent_books_once_without_releasing_unknown_risk` | NotSent/F=0 之后出现有效经济成交，正常账本记一次，恢复保守占用；查询重复不重复记仓/冻结，保持 ConflictHalted | 39 次检查通过 |
| `O06_same_key_changed_side_or_offset_preserves_economic_original` | 同成交键改变方向或开平字段；原经济事实、仓位和资源不覆盖，冲突输入保留；原事实的查询副本仍幂等 | 两个分支共 68 次检查通过 |

原基线 342 例 / 28,988 检查；现在 345 例 / 93,924 检查。检查数大增主要来自对同一 720 排列增加逐步 oracle，不等于新增了数万条独立业务场景，更不构成性能进步证明。独立表仅覆盖固定 Q=3 场景，不能外推任意历史、真实柜台顺序或全部撤成组合。

此次没有复现需要修改业务核心的缺陷；补的是此前不够直接的覆盖。正常经济事实优先、冲突停报、资源不提前释放和跨通道幂等，均继续由真实 Core/OMS/Ledger/Risk 组合完成。

## 3. 新的自动核验入口

- [m1a-contracts.json](../scripts/m1a-contracts.json)：24 条经源码审查的映射，包含源码路径、精确用例名、实际主张及剩余边界；不是从测试名字自动推导完整覆盖。
- [m1a-contract-gate.cjs](../scripts/m1a-contract-gate.cjs)：先调用原 verify-run 核验当前源码/归档/产物，再读构建时归档中的映射和测试声明，核验源码声明、编译注册表、聚合 PASS、CTest 逐例结果四方完整且唯一，并核对检查数。
- [check-m1a-contract-gate.cjs](../scripts/check-m1a-contract-gate.cjs)：34 个内存负控；只改副本，不改源码、旧日志、已完成报告或预览数据。

核验要求聚合 RESULT 唯一、0 失败、每例检查数大于零、总数等于逐例合计；CTest suite 及 testcase 不失败/跳过/禁用；每个 testcase 的 system-out 必须只对应自身的一例结果，并与聚合中的检查数相同。解析器针对仓库生成的单 suite CTest XML，不是通用 XML 解析库；整个文档不能夹带 suite 外的额外内容。

负控包括：漏/重复契约或用例、未构建源码、错误的正式验收/外部验证标记、J_TYPES 升格、编译注册表缺项/重复、PASS/RESULT 缺失或重复/失败/零检查/总数错误、JUnit 缺例/跳过/失败/禁用/错计数/额外根内容、单例内部自洽但跨层数量不一致、运行器错误退出码等。34/34 均按预期拒绝。

另外做了真实 CLI 负控：两次 `--output` 指向已有报告，均返回 1 且原报告哈希不变；11 月 30 日旧 run 作为当前输入时返回 1，错误为 `Source file set changed`。没有提供绕过当前源码校验的 historical 开关。

每个新 Debug/Release 都执行了原有 verify-run、12 项证据负控、三诊断校验、新契约映射、新 34 项负控及拒绝覆盖；加上一次旧 run 拒绝，共 15 条命令，实际退出码均与预期一致：[validation-exits.json](../evidence-local/2026-12-01-contract-gate/validation-exits.json)。预期失败不是被掩盖的业务失败。

新报告默认只输出摘要；指定 `--output` 时仅在全部核验成功后使用 `wx` 新建，不修改旧的 `M1A_CURRENT_TEST_MATRIX.md`、旧 evidence report 或 UI。没有调用会覆写历史矩阵/生成页面数据的 report-m1a.cjs。

## 4. 契约矩阵与未完成边界

24 条映射关联 93 个唯一具名用例，共 90,014 次整用例检查；同一用例可以关联多个契约，唯一集合只计一次。全套仍是 345 例 / 93,924 检查。不能把关联整例的检查数称为该契约专属断言数。

完整逐条源码、实际行号、用例及检查数在 [Release 机器矩阵](../evidence-local/2026-12-01-contract-gate/2026-12-01-contract-release-01-contracts.json) 和 [Debug 机器矩阵](../evidence-local/2026-12-01-contract-gate/2026-12-01-contract-debug-01-contracts.json)，两套矩阵相同。

| 契约 | 本地适用主张 | 不包含 |
|---|---|---|
| A01 | 强 ID、合约/日历/数量与作用域、错误来源阻断 | 真实 RB 目录、CTP 映射、多合约运行时 |
| A04 | 候选业务事务、资源/成交索引与业务 ID 不半提交 | 尝试序号/command ID/last_time 全回滚、磁盘事务、真实 bad_alloc 注入 |
| A05 | 最坏净仓/gross、自成交和未知单、亏缺保留 | 真实柜台风险、保证金或多账户聚合 |
| A06 | 六种开平、四桶和指定桶冻结 | 真实 CTP 持仓映射或完整换日恢复 |
| A07 | 撤成竞态、H 保留、只按可靠 L 释放 | 外部撤单语义认证或撤净承诺 |
| A08 | 重复/同键冲突、超量整笔 X | 外部成交身份作用域和完整事故恢复 |
| O01 | 不可信、负值、超 Q、错作用域不能形成 R | 真实来源证据策略认证 |
| O02 | 720 个固定排列的逐步 B/R/数量/资源 | 全输入或真实并发完备证明 |
| O03 | Q=3/B=1/F=2 后只释放 1，迟到成交记一次 | 实际柜台最终量保证 |
| O04 | F<B/F<R、矛盾终态、Rejected/NotSent 后迟到事实 | 真实未发送证明、Crash 未知发送恢复 |
| O05 | 查询/推送同经济身份幂等，不同 ID 不合并 | 传输 exactly-once、真实 TradeID 唯一性 |
| O06 | 同键数量/价格/关联/方向/开平变化保留原事实 | 全 SDK 编码/非法字节映射 |
| O07 | 超 Q 整笔入 X，风险保留且重复不再加 | 重启后异常账本恢复或真实事故复现 |
| O08 | 无精确 F 时保留 V/H，撤单响应不单独释放 | 真实字段可作最终量的资格 |
| O09 | 可比较新版本倒退/同版本矛盾冲突；旧观察不降低 R | 从时间戳猜测真实顺序 |
| P01 | 六开平与冻结竞争 | 外部接受平仓保证 |
| P02 | 外部/结算观察不覆盖业务桶；真实配置仍阻断 | 实际外部四桶映射、结算/权益核算 |
| P03 | 旧 day/epoch/CloseToday 与冻结保留；无新 anchor 停报 | DayAnchor 发布、完整覆盖和复位 |
| P04 | Li-Ci、双预算、覆盖唯一归属、替换原子性 | 真实查询水位与覆盖充分性 |
| P05 | Unknown/Excluded Ci=0；错误来源/币种/窗口阻断 | 现实账户现金、汇率或查询时点证明 |
| P06 | 订单转持仓不复制覆盖、费用不返还、撤单不虚增资金 | 真实保证金/费用结算全链路；部分检查为直接资源替换 |
| J_TYPES | supplied batch/prefix/ack 的值形状与连续关系 | J01–J07 的实际 Writer、文件同步、已知边界索引和发送资格 |
| K_TYPES | 授权/permit/命令/身份/expiry 的值描述 | K01–K07 完整运行时；已有本地门闩另属 M1C 部分 |
| Q_TYPES | run/query/session/recovery/loss/scope/page 形状与相关性 | Q01–Q09 完整覆盖、证书持久化和合格复位 |

统一结论是 `LOCAL_CONTRACT_TRACEABILITY_CHECK_PASSED`：实际本地测试及证据一致性通过，**不是自动证明业务语义完备，不是正式用户验收，不是外部验证**。哈希是字节完整性核对，不是抵御任意恶意重写的数字签名。

## 5. 限定 M1B 复核

保留 [原限定门槛](M1B_LOCAL_GATE_REVIEW.md) 及其中历史 278 例 / 28,304 次检查；本轮没有重写 LocalSim 或重复实现策略/规划。当前 345 例四方集合完整核验，也包含既有市场、策略、规划、查询和 Runner 用例。

| 范围 | 实际来源与本轮依据 | 限制 |
|---|---|---|
| profile | `tests/fixture.hpp`、`examples/*scenario.hpp` 和 `SimConfig`；账户/策略/合约/day、tick/手数、容量、预算/费用均在新源码归档中有哈希 | rb_FIXTURE/SHFE 是模型标签，不是真实挂牌合约或官方费率 |
| 确定性输入 | 固定脚本、显式逻辑时间与输入顺序；当前这些场景不使用 PRNG，因此 seed 为不适用，不能编一个随机种子 | 不是外部真实行情，也不保证自然并发每次同序 |
| A02/A03 | `market_state_tests.cpp`、`quote_strategy_tests.cpp`、`planner_tests.cpp`：缺档/年龄/重连/来源、库存抑制、撤旧等待/自身相交 | 顶档夹具与完整快照入口并存，不称全部来自真实协议 |
| 独立对端 | LocalSim 自己维护订单/成交/四桶/冻结/预算；`LOCALSIM_query_is_a_detached_snapshot_of_independent_state` 等当前通过 | 同进程内存状态，不是外部存活对端 |
| 查询补齐 | 缺行查询零调用、不足不释放；完整本地查询补投逐笔/精确撤单终态；迟到重复去重；Kill 保留 | complete 是本地同步查询边界，不是 RecoveryCertificate |
| 失败轨迹 | `EXPERIMENT_cleanup_replays_all_nine_attempts_including_three_rejections` 等保留 rejected attempts；原有单侧获批/另一侧拒绝的资源也继续保留 | 两侧计划不是两笔订单整体原子事务，回放不证明输入采集真实性 |
| 确定性导出 | 14 功能输出与两 Demo 的 48 项 hash 比较全部一致 | 不比较诊断计时，不等于持久化回放或性能提升 |

本轮只确认这些原有限定本地证据继续成立。策略不直接发网关，查询不直接覆盖账本，内存前缀不是 fsync，LocalSim 不证明 CTP。M1C 整体、M1D、M1E、M1F 的未完成项不因此消失。

## 6. 复现入口与下一步

仓库根 PowerShell，需要可用 MSVC 与 Node；必须选择新的构建目录名，不能重复下面已完成的名字。Node 例子中的 `RUN_NAME` 指你刚完成的新运行。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File project03/scripts/build-msvc.ps1 -RunName NEW_ASCII_RUN_NAME -Configuration Release
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
node project03/scripts/m1a-contract-gate.cjs NEW_ASCII_RUN_NAME --output NEW_CONTRACT_REPORT.json
if ($LASTEXITCODE -ne 0) { throw 'Contract evidence failed' }
node project03/scripts/check-m1a-contract-gate.cjs NEW_ASCII_RUN_NAME
if ($LASTEXITCODE -ne 0) { throw 'Negative controls failed' }
```

`NEW_CONTRACT_REPORT.json` 必须不存在；默认不指定 `--output` 时只读核验。脚本要求本次构建归档包含最新映射/脚本，当前源码必须与归档匹配。若后续改了 tests/scripts，就重新构建，不拿旧报告改标签。

原始证据在 `evidence-local/2026-12-01-contract-gate/` 与两个新 build-run 目录；本地保存不等于已提交或发布。本轮构建重叠，诊断计时只作格式/回归检查，不是五轮正式性能基线或优化证据。11 月 30 日封存证据及校验清单未修改。

第一工作包在本地工程范围完成上述可复现交付；正式阶段验收不由脚本代签。下一包仍是 [性能基线方案](PERFORMANCE_BASELINE_PLAN_2026-11-30.md)，应按明确任务单独实施，不借本轮补测试引入锁自由、对象池、更多线程或真实外部连接。
