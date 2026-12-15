# M1C Worker 生命周期自动验收记录

日期：2026-12-04（Asia/Tokyo）。本轮只补齐析构 fail-stop 的自动化 CTest 验收；不重构 LocalAdapterSession，不进入 adapterIngressSeq，不修改 CoreLoop、LocalDispatchGate 契约、V1.1 或 ADR。

## 1. 现有实现复核

重新核对：

- `LocalAdapterSession` 构造、析构、`start()`、`finish()`、`work()`。
- `worker_failure_` 的 `std::exception_ptr` 保存和重抛。
- `worker_failure_reported_` 对已报告失败的保护。
- `finish()` 正常路径的幂等和失败路径的重复重抛。
- gate、commands、cancels、fills、wake 的关闭顺序。
- worker join 和 CoreLease 释放。

当前触发 `std::terminate()` 的条件只有一个：worker 失败，但 owner 从未通过 `finish()` 观察到该失败，析构时在关闭 gate/队列/wake 并 join 后 fail-stop。正常析构、成功 `finish()` 后析构、已报告失败后析构均不会 terminate。本轮未发现需要修改生产源码的新缺陷。

## 2. 原自动化缺口

上一轮已有手动独立进程 probe，但没有正式 CTest death test。原先 CTest 只有 347 个单元用例，`WORKER_LIFECYCLE_destructor_fail_stop` 不存在。因此本轮不伪造红灯，只记录：这是自动化覆盖缺口，而不是已修复生产缺陷的重新失败。

## 3. 测试设计

新增测试辅助程序：

- `tests/worker_lifecycle_probe.cpp`
  - `normal`：正常创建、start、离开作用域，不调用 finish，期望退出 0。
  - `observed`：注入 `peer.model_epoch=0` 的 worker 异常，调用 finish 并捕获 `std::invalid_argument`，随后析构，期望退出 0 且不写 terminate marker。
  - `unobserved`：安装测试专用 terminate handler，注入同一 worker 异常，不调用 finish，离开作用域；handler 写入 `P03_WORKER_TERMINATE` marker 并 `_Exit(42)`。
- `tests/worker_lifecycle_death_test.cpp`
  - 父进程创建唯一 marker 路径，分别启动三个子进程。
  - Windows 使用 `CreateProcessA`、10 秒等待和 `GetExitCodeProcess`；POSIX 使用 `fork`/`waitpid`。
  - 不接受“任意非零”作为成功：`unobserved` 必须**同时**满足退出码 42 和 marker 内容精确匹配；普通异常/断言失败/测试程序自身故障返回 31/32/33/1/2/3 等都会失败。
- `CMakeLists.txt`
  - 新增 probe 和 death-test 两个测试目标。
  - 注册 `WORKER_LIFECYCLE_destructor_fail_stop`，Timeout 30 秒。
  - driver 在 MSVC 下补 `/EHsc`；不改变生产库编译语义。

## 4. 三场景结果

直接运行 driver：

```text
PASS normal destruction
PASS observed worker failure and safe destruction
PASS unobserved worker failure fail-stop (exit 42 + sentinel marker)
RESULT scenarios=3 failed=0
```

| 场景 | 期望 | 实际 |
|---|---|---|
| A 未观察失败 + 析构 | terminate 路径：exit 42 + marker | PASS |
| B 正常创建/销毁 | exit 0，无 marker | PASS |
| C finish 已报告异常后析构 | exit 0，无 marker | PASS |

driver 对三个子进程均执行 10 秒有界等待；运行结束后无残留 `p03_worker_lifecycle_probe` 进程。CTest 自身另有 30 秒超时。

负控：用一个只返回 42、但不写 marker 的 fake child 运行 driver，driver 以 exit 1 拒绝，stderr 为 `FAIL: terminate sentinel marker is missing or wrong`。这证明测试不是只看“非零退出码”。记录见 `death-test-negative.txt`。

## 5. Debug / Release / ASan

| 验证 | 结果 |
|---|---|
| Debug CTest | **348/348**；347 unit / 93,941 检查 / 0 失败；death test PASS |
| Release CTest | **348/348**；347 unit / 93,941 检查 / 0 失败；death test PASS |
| MSVC ASan CTest | **348/348**；347 unit / 93,941 检查；death test PASS；stderr 空 |
| 死亡场景状态 | exit 42 + `P03_WORKER_TERMINATE` marker |
| 普通失败区分 | 只有 exit 42 + marker 通过；31/32/33/1/2/3 等均失败 |
| 残留进程 | 0 |

证据目录：`evidence-local/2026-12-04-m1c-worker-lifecycle/`，包含 `death-test.stdout`、`death-test-negative.txt`、`debug-ctest.log`、`release-ctest.log`、`asan-ctest.stdout`、`asan-info.txt` 和 checksums。

## 6. 异常分类

| 情况 | 本轮状态 |
|---|---|
| worker 内部异常 | 保留原始 `exception_ptr`，finish 重抛；不转换为业务 `Error` |
| 业务拒绝 | 仍走 `StepResult.error` / dispatch 结果，不经过 worker 异常路径 |
| 队列正常关闭 | `QueueResult::Closed` / finish 关闭、排空、join；不 terminate |
| 运行时故障 | gate 关闭 `ReportLoss`，核心需显式 `sync_faults` |
| 未观察析构失败 | close/join 后 fail-stop；自动 death test 验证 |

## 7. TSan

TSan 本轮仍未执行：环境无 `clang++`/`g++`/`clang`/`clang-cl`，WSL 无 Linux 发行版，MSVC 不提供 TSan。ASan 结果不替代 TSan；记录见 `tsan-availability.txt`。

## 8. 修改清单

- 新增 `project03/tests/worker_lifecycle_probe.cpp`
- 新增 `project03/tests/worker_lifecycle_death_test.cpp`
- 修改 `project03/CMakeLists.txt`：测试目标、CTest 注册、MSVC `/EHsc`
- 未修改 `project03/src/`、`project03/include/`、业务测试、V1.1、ADR
- 前一批 `LocalAdapterSession` 修复保持不变

## 9. 剩余风险

1. `std::terminate()` fail-stop 策略仍需人工评审；自动测试验证的是终止路径，不是运行时策略选择。
2. `LocalAdapterSession` 仍未同步校验 `peer.model_epoch`、`max_orders/max_trades/max_cancels` 等 LocalSim 构造约束。
3. 无 TSan，worker/owner 并发交错仍缺竞争验证。
4. `finish()` 仍要求 owner 线程；跨线程关闭语义未扩展。
5. adapterIngressSeq、首失区间、关键收件箱完整故障语义不在本轮范围。

## 10. Git 与停止点

- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- V1.1、ADR001–ADR010：未修改
- 工作区：仅本轮测试辅助、CMake 测试注册、文档和此前性能诊断未提交
- 未提交、未 push

本轮只完成 Worker 生命周期自动化验收，到此暂停。
