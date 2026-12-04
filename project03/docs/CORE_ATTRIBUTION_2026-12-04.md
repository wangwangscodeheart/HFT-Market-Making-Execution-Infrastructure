# CoreLoop 成本归因：第一批

日期：2026-12-04（Asia/Tokyo）。范围：核心状态复制、关键业务组件代理、状态检查和完整 step 校准；不进入 M1C，不修改 `src/` / `include/` / 业务测试，不优化 CoreLoop。

## 1. 现有诊断核对

| 诊断 | 已覆盖 | 不覆盖 |
|---|---|---|
| `core_step_benchmark` | 固定六事件 `FIX_A1a` 场景，3,000 step | 无状态规模矩阵、无 P95、无组件分离 |
| `core_state_benchmark` | `ReferenceMark` 在 0/8/32/63 working/filled，800 step | 只有完整 step，无复制/风险/资金/检查归因 |
| `core_path_benchmark` | 9 类路径 × 4 规模 + filled ReferenceMark，五轮共 40,000 step | 只有完整 step，无组件分离 |
| `core_allocation_probe` | 4 类路径 × 4 规模，五轮共 2,000 次分配观察 | 只数分配，不测延迟 |

因此新增 `core_attribution_probe`，只补上述诊断无法替代的部分：`CoreState` 复制与销毁、`invariant`、`canonical_state`、风险计算/资源、资金视图/资源替换、Ledger/Position/OMS 单操作代理，以及 4 个完整 step 校准对照。完整 step 的正式分路径基线仍以 `core_path_benchmark` 为准。

## 2. 测量边界

- 组件代理只计时命名调用；对象准备、结果检查和输出均在计时外。
- 组件代理**不可相加**为完整 step；它们与完整 step 有重叠，且不包含 apply/重算/提交的完整组合。
- `state_copy` 只含复制构造；`state_copy_and_destroy` 含复制构造与副本析构。
- `canonical_state` 含返回字符串及流分配；它是外部审计/导出操作，不属于 `CoreLoop::step`。
- `whole_step_control` 只在稳定状态上重复 `ReferenceMark`，作为同进程校准，不替代 `core_path_benchmark` 的 fresh-fixture 分路径基线。
- 无队列等待、LocalRuntimeRunner 往返、CPU cycles/instructions/IPC/cache、open-loop 吞吐或 Journal 等待。

## 3. 运行与验证

| 项目 | 实际值 |
|---|---|
| HEAD | `f1bb5ac46533f4f5d0f78d72077c6620f9ed446b` |
| Debug / Release | 全新构建，各 CTest 345/345；聚合 345 例 / 93,924 检查 / 0 失败 |
| Release 归因采集 | 5 个独立进程串行；每进程 111 档 / 55,500 原始样本；合计 277,500 样本 |
| 每档样本 | 20 预热 + 500 测量，五轮合计 2,500 个观察/档 |
| 分位 | nearest-rank；表中为五轮合并观察 |
| P99.9 | **不支持结论**；每档仅 2,500 个合并观察 |
| Sanitizer | 本轮未执行 ASan/UBSan/TSan/LSan；历史 MSVC ASan 不能替代本轮源码 |
| 证据 | `evidence-local/2026-12-04-attribution-capture-02/`；原始 stdout、环境、命令、哈希和 50 个负控保留 |

## 4. 结果

单位：微秒。表中 P50/P95/P99 为五轮合并的 2,500 个观察；括号内为五轮各自 P50 的最小–最大范围。

| 组件 / 状态 | 背景 | P50 | P95 | P99 | 五轮 P50 范围 |
|---|---:|---:|---:|---:|---:|
| `state_copy` / unfilled | 0 | 0.2 | 0.4 | 0.5 | 0.2–0.4 |
| `state_copy` / unfilled | 63 | 12.9 | 14.2 | 17.5 | 12.5–13.9 |
| `state_copy` / filled | 63 | 20.1 | 22.0 | 27.1 | 19.2–20.4 |
| `state_copy_and_destroy` / unfilled | 63 | 19.3 | 20.8 | 23.0 | 18.8–19.7 |
| `state_copy_and_destroy` / filled | 63 | 29.6 | 35.1 | 43.1 | 28.8–29.8 |
| `invariant` / unfilled | 0 | 0.2 | 0.4 | 0.4 | 0.2–0.3 |
| `invariant` / unfilled | 63 | 18.7 | 20.4 | 22.3 | 18.0–19.3 |
| `invariant` / filled | 63 | 25.0 | 28.0 | 41.8 | 24.5–26.4 |
| `canonical_state` / unfilled | 0 | 9.1 | 13.5 | 14.8 | 7.1–12.5 |
| `canonical_state` / unfilled | 63 | 326.1 | 374.8 | 529.3 | 317.2–329.7 |
| `risk_calculate` / unfilled | 63 | 0.6 | 0.6 | 0.8 | 0.5–0.6 |
| `risk_resources` / unfilled | 63 | 1.1 | 1.2 | 1.5 | 1.0–1.1 |
| `funds_view` / unfilled | 63 | 0.3 | 0.4 | 0.4 | 0.3–0.3 |
| `funds_replace_resources` / unfilled | 63 | 3.0 | 3.5 | 4.3 | 2.8–3.4 |
| `ledger_insert` / unfilled | 63 | 0.2 | 0.3 | 0.3 | 0.2–0.2 |
| `position_book` / unfilled | 63 | <0.1 | 0.1 | 0.1 | 0.0–0.1 |
| `position_replace_freezes` / unfilled | 63 | <0.1 | 0.1 | 0.1 | 0.0–0.1 |
| `order_parts` / Q=1 | 0 | <0.1 | 0.1 | 0.1 | 0.0–0.1 |
| `order_observe_cumulative` / Q=1 | 0 | 0.1 | 0.1 | 0.1 | 0.1–0.1 |
| `order_observe_terminal` / Q=1 | 0 | <0.1 | 0.1 | 0.1 | 0.0–0.1 |
| `whole_step_control` / unfilled | 0 | 0.6 | 0.6 | 0.7 | 0.6–0.6 |
| `whole_step_control` / unfilled | 63 | 44.1 | 48.5 | 73.6 | 43.4–44.7 |
| `whole_step_control` / filled | 63 | 62.0 | 69.3 | 86.2 | 60.8–62.7 |

完整表见 [summary.json](../evidence-local/2026-12-04-attribution-capture-02/summary.json)。

## 5. 可证明的结论

1. **状态规模是完整 step 的主要成本轴。** 本校准对照从 0 到 63 个背景订单，unfilled P50 从 0.6 μs 升至 44.1 μs；filled 63 为 62.0 μs。该结论只针对稳定状态重复 `ReferenceMark`，不外推到 Submit/Trade 全路径。
2. **`CoreState` 复制是实质成本。** 63 个 unfilled 订单复制 P50 为 12.9 μs，约等于该 step 校准 P50 的 29%；filled 63 为 20.1 μs，约 32%。复制加销毁更高（19.3 / 29.6 μs），说明旧状态/副本析构也不可忽略。
3. **`invariant` 是实质成本。** 63 unfilled P50 18.7 μs，约 42%；filled 63 为 25.0 μs，约 40%。它不是单纯布尔检查，内部包含资源重建、风险计算和资金视图。
4. **单看 Risk/Funds/Position/Ledger 调用并不构成主要成本。** 63 订单下 `risk_calculate` 0.6 μs、`risk_resources` 1.1 μs、`funds_view` 0.3 μs、`funds_replace_resources` 3.0 μs、`ledger_insert` 0.2 μs、Position 操作 <0.1 μs。成本主要来自这些操作与复制、重算、检查的组合。
5. **`canonical_state` 是外部审计成本，不属于 step。** 63 订单 P50 326.1 μs，远高于完整 step 校准；不能把它加入核心热路径，也不能用它的成本解释 step 延迟。
6. **OMS 单操作代理远低于微秒级。** 在本夹具 Q=1 下，`parts`/累计/终态观察均约 0.0–0.1 μs；这不是完整 OMS 组合或真实回报路径的证明。
7. **尾部仍有明显抖动。** 完整 step 校准 filled 63 的 P99 为 86.2 μs、最大 252.5 μs；各轮 P99 范围 71.6–100.1 μs。P99.9 不支持结论。

## 6. 仍需验证的假设

- 未做调用栈、allocator 归因或 CPU 硬件计数器；不能把复制/资源替换的耗时进一步精确分摊到具体容器或分配点。
- 组件代理与完整 step 不是可加减关系；上述百分比只是同规模对照，不是严格预算分解。
- 未测提交路径的 `SubmitOrder`/成交/撤单完整组合；`core_path_benchmark` 的 fresh-fixture 数据仍是该部分主证据。
- 未测队列等待、双上下文往返、锁竞争、CPU 调度、open-loop、吞吐和真实 Journal 等待。
- 仅一台 Windows/MSVC 机器；未做 Linux/GCC/Clang、TSan 或跨构建配置性能比较。
- 未执行本轮 Sanitizer；未验证多合约/多账户规模。

## 7. 源码差异与停止点

- 修改：`project03/CMakeLists.txt`，仅增加 `p03_core_attribution_probe` 目标。
- 新增：`project03/diagnostics/core_attribution_probe.cpp`、`project03/scripts/capture-core-attribution.ps1`、`project03/scripts/check-core-attribution-probe.cjs`、本报告。
- 未修改：`project03/src/`、`project03/include/`、`project03/tests/`、V1.1、ADR。
- 未新增 Queue Benchmark 或 RuntimeRoundtrip Benchmark。
- 未提交、未 push。第一批到此暂停，等待审查。
