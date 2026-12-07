# M1D-R2B2A-C3-FAULT-TOKEN-TEST-FIX 报告

日期：2026-12-07。授权范围：仅修复测试时序假设、补充确定性契约测试、必要的契约文档澄清与回归；未修改 C3 生产状态机，未 commit/push/reset/clean，未进入 R2-B3/B4。

## 1. 实际 Git 状态

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；分支 `main`；HEAD = `104fb5e6c00234ef8901235a72896035804a2c77`。
- 本轮修改（2 个已跟踪文件）：
  - `project03/tests/journal_worker_tests.cpp`
  - `project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`（仅 §6 补充 1 行生命周期说明）
- `project03/CMakeLists.txt` 的 `M` 来自上一轮 R2-B2A 接线，本轮未改。
- `git diff -- project03/src project03/include` 为空：**生产源码零修改**。
- 未跟踪文件（Coordinator 候选、报告、`.idea/`、遗留探针）保持原状。

## 2. 原失败测试与断言

`JOURNAL_WORKER_e2_fault_with_queued_residue_stop_bounded`（修改前第 1320 行）。确定性窗口下第一个错误断言为原第 1346 行：

```text
CHECK_EQ(faulted.admission.in_flight_batches,std::size_t{0});
```

该断言把“Faulted 已发布”误当作“in-flight 已结算”。合法窗口为：

```text
Faulted + AdmissionClosed + queued=1 + in_flight=1
```

`complete_item()` 后才 `in_flight=0`。原测试在断言抛出后还因未观测 stop 触发析构 fail-stop（exit 3 / ASan `0xc0000409`），掩盖了真实失败点。

## 3. 精确时序（源码 + 确定性探针）

1. `fail_closed`：`admission_.close()`、`wake_.close()`（`journal_worker.cpp:114-115`）。
2. 在 `state_mutex_` 内置 Faulted 并 notify（`:116-119`）。
3. 调用 `fault_hook`（`:120`）；测试在此冻结。
4. `fail_closed` 返回后，故障路径执行 `complete_item()`：`admission_.complete` 释放 token（`:243-247`、`:231-239`）。
5. Worker 线程返回；`stop()` join 后才关闭文件（`:176-191`）；queued residue 按 C3-E 保留。

确定性探针（`fault_hook` 冻结 + `after_take_hook` 第 2 批抛异常）得到：

| 时刻 | state | written/durable/admitted | queued | in-flight |
|---|---|---|---|---|
| 故障前 | Running | 0/0/3 | 3 | 0 |
| **Faulted 发布、complete 前（冻结）** | **Faulted** | **1/1/3** | **1** | **1** |
| complete 后 | Faulted | 1/1/3 | 1 | 0 |
| stop/join 后 | Faulted | 1/1/3 | 1（残留，合法） | 0 |

预算在窗口内始终有界；durable 前缀连续；无虚假 durable、无 double complete、无 UAF、异常被保存。

## 4. 最小测试修改

仅改 `journal_worker_tests.cpp`：

1. 新增 `wait_for_snapshot(worker, predicate, timeout)`：1ms 有界谓词轮询，仅等待明确状态，不是固定睡眠。
2. 原测试：
   - 加入 `WorkerStopGuard`，断言失败时也能正常 stop，不再产生掩盖性 terminate。
   - `wait_for_processed` 后先等待 `state==Faulted`，再断言 `AdmissionClosed`/`!accepting`。
   - 过渡窗口断言 `in_flight_batches <= 1`，并检查 queued+in-flight 的 wire/memory 总预算不超上限。
   - 保留 ACK（旧 durable 接受、future 拒绝）与新 admission 拒绝。
   - 随后有界等待 `in_flight_batches==0`，再断言 in-flight wire/memory 归零、queued=1 且预算有界。
   - stop/join 后断言 `joined/closed/!timed_out`、无 exception（I/O 故障路径）、close 恰好一次、重复 stop 幂等。
3. 未删除任何预算/所有权断言；未放宽资源上界；未用固定 sleep 替代同步；新增了更多断言。

## 5. 新增确定性契约测试

`JOURNAL_WORKER_e2_fault_publication_token_release_window`（`journal_worker_tests.cpp:1404`）：

- `before_take_hook` 冻结首批取数，`after_take_hook` 在第 2 批抛异常触发故障，`fault_hook` 在 Faulted 发布后冻结。
- 冻结窗口断言：`Faulted`、`closed`、`!accepting`、`queued=1`、`in_flight=1`、`admitted/produced=3`、`written/durable=1`、last boundary=batch1、queued+in-flight wire/memory ≤ 上限。
- 冻结期间验证新 admission 返回 `Stopped` 且不消耗 sequence；ACK 接受 batch1、拒绝 batch2 且零 I/O。
- 释放后等待 `in_flight=0`；断言 queued residue=1、in-flight wire/memory=0。
- `stop()` 后断言 `!ok`、`joined`、`closed`、`!timed_out`、`exception != nullptr`（注入异常保留）、close=1；二次 stop 幂等且 exception 仍保留。

## 6. 100 次重复执行

| 用例 | 运行 | 成功 | 失败 | 退出码 |
|---|---|---|---|---|
| 原失败测试 | 100 | **100** | 0 | 全 0 |
| 新增确定性测试 | 100 | **100** | 0 | 全 0 |

日志：`evidence-local/2026-12-07-m1d-r2b2a-c3-testfix/repeat-100-debug.log`。修复前同用例 30 次失败 6 次；现已消除。

## 7. 专项结果（Debug）

- C3 Worker：**70/70**（新增 1 项）
- E2：**15/15**
- E3+E4：**13/13**
- Coordinator：**37/37**
- Admission + Queue/Wake：**26/26**
- C2（C2D/Sink/d2/d3）：**28/28**
- C1（JournalFile/Types/Format）：**65/65**
- Worker death + lifecycle：**2/2**

## 8. 全量结果

| 配置 | CTest | 聚合 | 备注 |
|---|---|---|---|
| Debug | **649/649 PASS** | 647 / 0 / 97,647 | exit 0 |
| Release | **649/649 PASS** | 647 / 0 / 97,655 | exit 0 |
| MSVC ASan | **649/649 PASS** | 647 / 0 / 97,647 | stderr 0 字节；无 ASan marker |

- `/W4 /WX`：三种配置编译日志 `warning C`/`error C`/`error LNK` 均为 0；仅有 MSB8029（Temp 构建目录）与 LNK4300（ASan 忽略 incremental）环境警告。
- 证据：`evidence-local/2026-12-07-m1d-r2b2a-c3-testfix/`（build/ctest/aggregate 日志、asan stderr、diff、git status）。

## 9. 生产代码是否修改

**完全未修改。** `git diff --project03/src --project03/include` 为空；JournalWorker、AdmissionQueue、JournalWriter、JournalFile、C2/C3-D 语义均未改动。唯一非测试改动是 C3-D 契约 §6 的一行澄清：

> Faulted 表示故障已发布且 Admission 已 close-first 关闭，不表示 in-flight 已结算或 Worker 已 Joined；`Faulted + AdmissionClosed + in-flight=1` 是合法过渡态；只有 stop/join 后最终快照要求 in-flight=0，queued residue 按 C3-E 保留。

未修改 V1.1、ADR001–010 或业务语义。

## 10. 是否清除 R2-B2A 验收的测试阻断

**已清除。** 原测试 100/100、三配置全量 649/649、专项全绿；测试现在正确区分 Faulted 发布与资源结算，并继续严格验证 Admission 拒绝、预算上界、序号/前缀、queued residue、token 单次释放、stop/join、close 次数、异常保留与 fail-stop 回归。

**最终结论：PASS。**
