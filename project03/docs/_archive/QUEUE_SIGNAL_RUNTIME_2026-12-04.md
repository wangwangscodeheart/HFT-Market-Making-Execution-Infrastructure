# Queue / WorkSignal / RuntimeRoundtrip 性能诊断：第二批

日期：2026-12-04（Asia/Tokyo）。只测本地队列、WorkSignal、LocalRuntimeRunner；不优化、不进入 M1C、不接入真实交易对端。修改范围仅限 diagnostics、采集/验证脚本、CMake 目标和本报告。

## 1. 复用的现有实现与测试夹具

- 队列直接使用 `p03/bounded_queue.hpp` 的既有 mutex/CV 实现；没有新队列、没有替换同步原语。
- WorkSignal 直接使用 `p03/work_signal.hpp`；没有修改其 API。
- Runtime 直接使用 `p03/local_runtime_runner.hpp`、`LocalAdapterSession` 和 LocalSim；配置来自 `examples/local_sim_scenario.hpp` 与 `examples/demo_scenario.hpp`。
- 线程角色、等待检测、关闭/排空、5 秒截止时间和 per-producer FIFO 校验参考既有 `bounded_queue_tests.cpp`、`work_signal_tests.cpp`、`local_runtime_tests.cpp`。
- 未新增 Queue 实现，未改 `src/`、`include/`、`tests/`。

## 2. 测量边界

**直接测量**

- Queue：`push_until`/`try_push`/`pop_until`/`try_pop`/`close` 的调用耗时；入队/出队时间戳差；`BoundedQueue` 自身快照的 high-water/final size。
- WorkSignal：`notify` 到 waiter 返回、`close` 到 waiter 返回、通知前已 pending 时的立即 wait、无 waiter 的 close 调用。
- Runtime：owner 线程上的 `RuntimeStart`、`SubmitOrder`、`RuntimePump`、`RuntimeFill`、`RuntimeFinish` step；owner 观测的 outcome-ready 与 owner-applied roundtrip。

**只能推断**

- Runtime 的 worker-only 执行时间、LocalAdapterSession 内部队列驻留、report-delivery 时间戳、poll 间隔均没有直接测量点；`post_submit_inferred` 只是“submit 返回到 owner 首次观察到 pending”的差值，可能为 0，且包含 worker 调度、队列、回报投递和轮询，不是纯 worker 时间。
- LocalSim 是本地模拟对端，**不是交易所，也不是 CTP**；不得把 runtime roundtrip 当作真实执行延迟。
- 各组件延迟不可相加；没有用组件和替代端到端延迟。

## 3. 运行与验证

| 项目 | 实际值 |
|---|---|
| HEAD | `f1bb5ac46533f4f5d0f78d72077c6620f9ed446b` |
| Debug / Release | 全新构建，各 CTest 345/345；聚合 345 例 / 93,924 检查 / 0 失败 |
| 采集 | 5 个独立 Release 进程串行；每进程 29 档 / 23,500 原始样本；合计 117,500 样本 |
| 基础样本 | `--samples 500`；1P1C 每进程 2,000 次生产/消费；2P1C 每进程 4,000 次（每生产者 1,000）；其余档每进程 500 次 |
| 分位 | nearest-rank；表中为五轮合并观察 |
| 有界性 | Queue 等待 5 秒截止；WorkSignal 用 close 唤醒；Runtime pending 等待 5 秒截止；五轮全部退出 |
| P99.9 | **不支持结论**；每档合并观察最多 10,000，远低于稳定尾部所需量 |
| Sanitizer | 本轮未执行 ASan/UBSan/TSan/LSan；历史结果不能替代本轮源码 |
| 证据 | `evidence-local/2026-12-04-queue-capture-01/`；含原始 stdout、环境/电源/亲和、命令、源码与二进制哈希、验证输出、`summary.json`、`checksums.sha256` |

## 4. Queue 结果

单位：微秒。每档五轮合并；最后一列为五轮 P50 最小–最大范围。

| 场景 / 指标 | 线程 | 操作数 | high-water | P50 | P95 | P99 | 五轮 P50 |
|---|---|---:|---:|---:|---:|---:|---:|
| 1P1C enqueue | 1P/1C | 2,000 | 64 | 0.1 | 2.3 | 4.1 | 0.1–1.5 |
| 1P1C dequeue | 1P/1C | 2,000 | 64 | 0.1 | 2.4 | 4.4 | 0.1–1.5 |
| 1P1C residence | 1P/1C | 2,000 | 64 | 10.7 | 72.4 | 130.1 | 2.8–37.3 |
| 2P1C enqueue | 2P/1C | 2,000 | 64 | 0.1 | 3.7 | 11.1 | 0.1–0.2 |
| 2P1C dequeue | 2P/1C | 2,000 | 64 | 0.1 | 2.1 | 4.5 | 0.1–0.1 |
| 2P1C residence | 2P/1C | 2,000 | 64 | 18.7 | 68.2 | 174.2 | 8.3–31.0 |
| full reject | 单线程顺序角色 | 500 | 8 | <0.1 | 0.1 | 0.1 | 0.0–0.0 |
| empty pop timeout (1 ms deadline) | 单线程 | 500 | 1 | 15,799.8 | 16,211.6 | 16,485.0 | 15,641.8–15,905.4 |
| full push timeout (1 ms deadline) | 单线程 | 500 | 1 | 15,762.7 | 16,233.1 | 16,509.2 | 15,702.2–15,807.5 |
| close call | 单线程 | 500 | 8 | 0.1 | 0.2 | 0.2 | 0.0–0.1 |
| close drain | 单线程 | 500 | 8 | 0.5 | 0.7 | 0.7 | 0.1–0.7 |
| wait pop | 1P/1C | 500 | 1 | 4.6 | 10.1 | 50.3 | 1.6–5.2 |
| wait wake-to-pop | 1P/1C | 500 | 1 | 1.0 | 2.8 | 13.7 | 0.3–1.1 |

所有 Queue 档位：`final_size=0`、`closed=true`、FIFO 校验通过；满队列拒绝保留消息值；关闭后 push/pop 返回 `Closed`。

**关键事实**：1 ms deadline 的 timeout 实际约 15.8 ms。这不是队列临界区成本，而是该 Windows 环境的 CV/定时器等待粒度；后续若比较 timeout 成本，必须固定并报告系统定时器配置，不能把它解释为 `push/pop` 延迟。补充复核（`timeout-platform-recheck.txt`，临时探针，20 样本/档）显示 1/5/10/15 ms deadline 均约 15.8–15.9 ms，16/20 ms 约 30.9–31.9 ms，50 ms 约 62.7 ms，符合约 15.6 ms 的等待量化；这是平台观测，不是已证明的队列缺陷。

## 5. WorkSignal 结果

| 场景 | 线程 | 操作数 | P50 | P95 | P99 | 五轮 P50 |
|---|---|---:|---:|---:|---:|---:|
| notify wake | 1 waiter/1 notifier | 500 | 1.6 | 4.0 | 11.3 | 0.8–3.0 |
| close，无 notification wake | 1 waiter/1 closer | 500 | 0.9 | 2.0 | 4.3 | 0.7–1.1 |
| notify 后立即 wait | 单线程 | 500 | <0.1 | 0.1 | 0.1 | 0.0–0.0 |
| close call（无 waiter） | 单线程 | 500 | <0.1 | 0.1 | 0.1 | 0.0–0.1 |

`WorkSignal` 没有 timed wait API，因此 **timeout 不可测**，也不能在未批准情况下修改生产头文件。Timeout 成本改由 `BoundedQueue::pop_until/push_until` 覆盖；`no_notification` 档只测 close 唤醒，不把阻塞时长误报为操作成本。

## 6. RuntimeRoundtrip 结果

单位：微秒；LocalSimulator 本地往返，不是交易所/CTP 延迟。

| 阶段 | 类型 | P50 | P95 | P99 | 五轮 P50 |
|---|---|---:|---:|---:|---:|
| start step | 直接 | 10.8 | 14.0 | 22.1 | 10.3–11.1 |
| submit step | 直接 | 14.5 | 19.5 | 28.3 | 13.7–14.8 |
| accept ready（owner 观测） | 直接 | 14.8 | 35.1 | 92.1 | 13.9–15.1 |
| accept post-submit | 推断 | 0.1 | 11.6 | 74.9 | 0.1–0.1 |
| accept pump step | 直接 | 13.5 | 16.4 | 23.2 | 13.1–13.9 |
| accept roundtrip（submit→pump 返回） | 直接 | 28.6 | 53.4 | 110.2 | 27.6–29.0 |
| fill submit step | 直接 | 14.4 | 17.4 | 26.1 | 13.7–15.1 |
| fill ready（owner 观测） | 直接 | 14.6 | 23.7 | 79.3 | 13.8–15.6 |
| fill post-submit | 推断 | 0.1 | 0.6 | 61.6 | 0.1–0.1 |
| fill pump step | 直接 | 15.8 | 18.8 | 30.4 | 15.1–16.2 |
| fill roundtrip（fill→pump 返回） | 直接 | 30.6 | 44.6 | 104.9 | 29.1–31.5 |
| finish step（close/drain/join） | 直接 | 20.8 | 33.5 | 102.8 | 20.1–22.0 |

每档 500 个 runtime 实例；每个实例执行 ReferenceMark → Start → Submit → Pump(accept) → Fill → Pump(fill) → Finish。所有实例完成、worker join、最终 booked=1；无 5 秒等待超时。

**解释限制**：`post_submit_inferred` 的 P50 可接近 0，因为回报可能在 submit 返回前已到达；P99 才反映等待尾部。它包含 worker 调度、LocalAdapterSession 队列、回报投递和 owner 轮询，不是 worker-only 执行时间。`ready` 和 `roundtrip` 是 owner 观测值，也包含轮询间隔。

## 7. 可证明结论

1. 既有 mutex/CV 队列在 1P1C/2P1C 下可完成 2,000 次/进程的有界传递；FIFO、满拒绝、关闭、排空和 5 秒截止均未出现死锁。
2. 1P1C 队列驻留 P50 10.7 μs，2P1C 18.7 μs；多生产者增加驻留和尾部，但两种配置的 P95 接近（72.4 vs 68.2 μs），P99 明显变差（130.1 vs 174.2 μs）。
3. 队列调用本身的中位延迟约 0.1 μs；主要等待来自 CV 调度/唤醒，而不是临界区。
4. WorkSignal 通知唤醒 P50 1.6 μs、close 唤醒 0.9 μs；通知前 pending 时 wait 基本为 0。该 API 无 timed wait，timeout 只能在 Queue 上测。
5. 1 ms Queue timeout 实际约 15.8 ms，说明该 Windows 环境的等待粒度约 15.6 ms；timeout 数据不能当作队列操作延迟。
6. LocalSimulator runtime 的 owner-applied roundtrip P50 约 28.6 μs（accept）和 30.6 μs（fill）；尾部 P99 约 110/105 μs。该结果只描述本机 LocalSim 两上下文，不是交易所或 CTP 延迟。
7. worker-only 执行、内部队列驻留和 report-delivery 时间仍不可直接证明；不能由组件耗时相加替代 roundtrip。

## 8. 仍需验证

- 未做 CPU cycles/instructions/IPC/cache、allocator 归因、锁竞争 profiling 或调度跟踪。
- 未做 open-loop/吞吐、批处理、不同队列容量扫描、优先级/亲和性或跨 NUMA。
- 未测真实交易所/CTP；未测 JournalWriter、WebBridge、M1C 完整交错。
- 仅 Windows/MSVC 一台机器；timeout 受系统定时器粒度影响。
- 本轮未执行 Sanitizer；未做 TSan 竞争验证。
- P99.9 不支持结论；每档合并观察最多 10,000。

## 9. 源码差异与停止点

- 修改：`project03/CMakeLists.txt`，新增 `p03_queue_signal_runtime_probe` 目标。
- 新增：`project03/diagnostics/queue_signal_runtime_probe.cpp`、`project03/scripts/capture-queue-signal-runtime.ps1`、`project03/scripts/check-queue-signal-runtime-probe.cjs`、本报告。
- 未修改：`project03/src/`、`project03/include/`、`project03/tests/`、V1.1、ADR。
- 未新增队列实现，未替换 mutex/CV，未优化 CoreLoop，未实现 JournalWriter/WebBridge/CTP。
- 未提交、未 push。第二批到此暂停，等待审查。
