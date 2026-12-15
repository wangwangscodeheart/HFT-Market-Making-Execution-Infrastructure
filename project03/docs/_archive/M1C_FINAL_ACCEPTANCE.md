# M1C Final Acceptance

日期：2026-12-04（Asia/Tokyo）。范围：M1C 最终并发收口与整体验收；不进入 M1D，不接入 CTP，不修改 CoreLoop 单写者模型、LocalDispatchGate 契约、V1.1 或 ADR。

## 1. 基线

| 项目 | 状态 |
|---|---|
| HEAD | `f1bb5ac46533f4f5d0f78d72077c6620f9ed446b` |
| `origin/main` | 同一 commit |
| 分支 | `main` |
| V1.1 | 哈希与 freeze 清单一致 |
| ADR001–ADR010 | 10/10 哈希一致 |
| 提交/推送 | 未提交、未 push |

工作区仍包含此前性能第三切片和 M1C 的未提交改动；本轮新增 M1C 最终测试、测试访问收口和验收文档。

## 2. 本轮源码差异

| 文件 | 本轮变化 |
|---|---|
| `include/p03/local_adapter_session.hpp` | 保留单一 private `LocalAdapterTestPeer` friend；无 public 测试接口 |
| `tests/local_gate_tests.cpp` | 新增 `LocalCriticalInbox` Closed/Full 区分测试 |
| `tests/local_adapter_tests.cpp` | 新增异常 Closed 适配器测试；正常 finish 明确断言无 `ReportLoss` |
| `project03/CMakeLists.txt` | 测试注册保持；未引入新生产接口 |
| `docs/M1C_FINAL_ACCEPTANCE.md` | 本验收记录 |

未修改：`project03/src/` 中 CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger；V1.1；ADR。

## 3. 专项复核

### 3.1 LocalCriticalInbox 异常 Closed

新增：

- `GATE_closed_inbox_is_not_reclassified_as_report_loss`
- `GATE_full_inbox_still_records_report_loss_after_closed_change`
- `ADAPTER_ingress_abnormal_report_close_is_not_normal_completion`

结果：

- `close()` 正常/异常关闭产生的 `Closed` 不再被 inbox 重新分类为 `ReportLoss`；
- `Full` 仍然关闭 `ReportLoss` 并记录 lossGeneration；
- adapter 在 `normal_shutdown_ == false` 时收到 `Closed` 会关闭 `ReportLoss`，不是正常完成；
- 正常 `finish()` 的测试明确断言 gate reasons 不含 `ReportLoss`。

### 3.2 LocalAdapterTestPeer

复核结论：保留**单一 private friend**，不增加 public 方法、不改变布局/ABI、不参与生产行为。曾考虑用 `P03_TESTING` 宏包住 friend，但这会让 test TU 与 library TU 看到不同的类定义，存在 ODR 风险，因此未采用。friend 仅是测试注入 seam；生产调用者无法取得任何新增接口。

### 3.3 Ingress fault 边界

- 首故障完整保留；后续只更新饱和 `fault_count` 和最后观察时间；
- `missing_count` 使用饱和加法；Gap 首失/末失边界为 `expected..observed-1`；
- `CounterExhausted` 不回绕、不产生 seq 0，Core reason 使用 `CounterExhausted`；
- DeliveryFull 精确保留第一个未成功投递 seq，并停止后续投递；
- `first_observed_at`/`last_observed_at` 是 owner 观察时间；首失 seq 精确，但精确 producer 失败时刻未跨线程记录。

### 3.4 finish / submit / pump / receive

覆盖：

- 正常 finish 幂等和资源释放；
- worker 异常经 finish 原样重抛，重复 finish 保持同一失败；
- 未观察析构失败 fail-stop；
- Full/Closed/排空；
- checked receive 不绕过 seq 校验；
- 并发 submit 与 finish 交错；
- 异常 reports 关闭不被当作正常完成；
- 无残留 worker/探针进程。

## 4. Queue / WorkSignal 并发验证

已有真实线程测试覆盖：

- 1P1C/2P1C FIFO、容量、Full、Closed、drain；
- blocked producer/consumer 唤醒；
- WorkSignal notify/wait/close、通知合并、close 唤醒；
- Worker 异常与 owner finish；
- adapter 异常关闭时投递被 fence。

本轮 focused CTest 选择 16 项相关测试，全部通过（`focused-ctest.log`）。未观察死锁、丢失唤醒、悬挂线程或重复消费。

延迟归类继续沿用性能第三切片证据，不把不同层混为一谈：

- 队列操作延迟：约 0.1 μs 级调用；
- 队列等待/驻留：1P1C P50 10.7 μs，2P1C P50 18.7 μs；
- LocalSimulator Runtime roundtrip：accept/fill P50 约 28.6/30.6 μs，P99 约 110/105 μs；
- 这些数值不是交易所/CTP 延迟，也不能用组件相加替代 roundtrip。

## 5. TSan 环境

环境准备失败，具体原因：

- `clang++`、`g++`、`clang`、`clang-cl` 不在 PATH；
- Visual Studio LLVM 目录只有 `clang-format.exe`、`clang-tidy.exe`，没有编译器驱动；
- `wsl.exe -l -v` 返回未安装发行版（exit -1）；
- `docker`、`podman` 均不存在；
- MSVC 19.44 不提供 ThreadSanitizer。

因此 **TSan 未执行**，无 TSan 结论。没有安装发行版、包或容器运行时；ASan 结果未替代 TSan。替代验证边界是真实线程交错测试 + 有界 deadline + ASan，但这不能证明不存在数据竞争。

## 6. 最终回归

| 验证 | 结果 |
|---|---|
| Debug CTest | **370/370**；369 unit / 94,176 检查 / 0 失败 |
| Release CTest | **370/370**；369 unit / 94,176 检查 / 0 失败 |
| MSVC ASan CTest | **370/370**；369 unit / 94,176 检查；stderr 空 |
| Worker death test | 3 scenarios PASS（normal、observed、unobserved fail-stop） |
| Adapter Ingress tests | 全部通过（tracker + adapter integration） |
| Queue/WorkSignal focused | 16/16 PASS |
| 残留进程 | 0 |

## 7. 证据

`project03/evidence-local/2026-12-04-m1c-final/`：

- `debug-*`、`release-*` 日志、toolchain、run status；
- `asan-ctest.stdout`、`asan-info.txt`；
- `focused-ctest.log`；
- `fault-injection.txt`；
- `tsan-availability.txt`；
- `git-status.txt`、`tracked-diff.patch`；
- `checksums.sha256`（18/18 文件匹配）。

## 8. 剩余限制

1. 无 TSan；并发正确性仍不能宣称“无数据竞争”。
2. 首失 seq 精确，但 producer 失败时刻只有 owner 观察时间，未跨线程记录精确 mono 时间。
3. 细粒度 ingress fault 保留在 Adapter，不进入 Core 持久状态；M1D 才能持久化。
4. 无真实 CTP、WebBridge、四上下文、JournalWriter；LocalSim 不是交易所。
5. 异常 reports 关闭路径已直接注入验证，但生产代码目前没有关闭 `reports_` 的正常路径。
6. 未做 open-loop/CPU 性能优化；无未经证据支持的优化。

## 9. 停止点

M1C 最终并发收口和整体验收完成。未提交、未 push，暂停等待最终审查与提交授权。
