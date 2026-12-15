# M1D Phase C C3-D P1-1 Independent Fix Acceptance

日期：2026-12-06（Asia/Tokyo）。本轮只读审查 + 独立测试执行 + 本报告；未改生产源码/测试/CMake/C2/V1.1/ADR，未 commit/push/reset/clean，未进入 C3-E/Recovery/Dispatch Gate。

## 1. 基线

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；分支 `main`
- HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`
- 本轮修改文件与修复候选一致（`journal_worker.hpp/.cpp`、`journal_worker_tests.cpp`；death probe/test 为 C3-C P1 历史改动）。
- 源码清单 Debug/Release 同源 `ef078714…32f20`（与修复报告一致，证明被验源码即修复候选）。
- protected tracked diff 为空：C2 Writer/Admission/File、Core/OMS/Risk/Funds、CMake、V1.1、ADR001–010。

## 2. 修复正确性（逐项独立核查）

1. **prepare 在共享修改之前**：`publish_writer`（`journal_worker.cpp:86-101`）先在锁外完成 `if(hook)`、`next_written=snapshot.last_written`、`if(hook)`、`next_durable=snapshot.last_durable`；进入 `state_mutex_` 前无任何共享写。
2. **Prepare 失败保留旧 Snapshot**：共享字段仅在锁内 commit 写；prepare 抛异常时 `writer_produced_/written_/durable_/last_written_/last_durable_/snapshot_version_` 均不变。
3. **Commit 严格不抛**：锁内仅标量写、两次 `optional<Boundary>` move、`++version`、`notify_all`；`std::lock_guard` 获取失败发生在任何写之前。
4. **noexcept 证明覆盖真实提交表达式**：`static_assert` 覆盖 `JournalBatchBoundary` 与 `std::optional<JournalBatchBoundary>` 的 move ctor/assign（`journal_worker.cpp:11-20`）；独立编译探针确认 Boundary copy 非 nothrow、move/optional move nothrow。提交表达式 `last_written_=std::move(next_written)` 即 `optional` move 赋值。
5. **同一临界区**：sequence、完整 Boundary、`snapshot_version_` 在同一个 `state_mutex_` 临界区内更新。
6. **ACK 不受失败 Publish 影响**：ACK 只读 `last_durable_/last_acknowledged_`；失败 publish 未修改它们。ACK 仍为两阶段 prepare→nothrow commit（`:329-356`）。
7. **异常保留 + fail-closed**：prepare 异常由 per-item `catch(...)`（`:274-275`）以 `std::current_exception()` 传给 `fail_closed`；测试验证 `stop().exception` 为原始 `std::bad_alloc`。
8. **三条路径**：append publish（`:251`）与 sync publish（`:263`）都走 `publish_writer`。final sync 在 `durable==written` 时为 no-op（`journal_writer.cpp:92-93`）；per-item 已逐批 sync，故 final sync 无新 durable 可发布；若 final sync 失败则 `fail_closed`（不发布）。
9. **无其他部分发布入口**：源码中 `writer_produced_/written_/durable_/last_written_/last_durable_` 的写仅出现在 `publish_writer`（`:94-98`）；`last_acknowledged_` 写仅在 ACK（`:353`）；`snapshot_version_` 所有写均在 `state_mutex_` 内。

## 3. Prepare 移到锁外的新并发风险

- **Snapshot 来源稳定**：`ws=writer_.snapshot()` 取自唯一 Worker 线程；`JournalWriter` 只由该线程访问。
- **唯一发布者**：Worker 串行执行 append→publish→sync→publish；prepare→commit 之间无其他 Writer 发布者。
- **Owner 不修改输入**：ACK 改 acknowledged；Stop 改 phase/state/admission/file；Snapshot 只读。均不触碰 prepare 读取的 writer 前缀。
- **无旧覆盖新**：每次 publish 前取新 `ws`，提交顺序与调用顺序一致。
- **version 与状态不脱节**：`snapshot_version_` 只在 commit 内、所有字段写完后自增；prepare 失败不自增（测试断言精确增量）。
- **无锁序反转**：`publish_writer` 只取 `state_mutex_`，不取 admission/queue；prepare 不持任何锁。

## 4. publish_prepare_hook 审查

- 仅在 Worker 线程、`publish_writer` prepare 阶段、**state 锁外**执行。
- 用于确定性注入；生产默认空，`if(hook)` 守卫，不改变业务语义（noop 测试通过）。
- 抛异常走正常 per-item catch → `fail_closed`（测试为 `bad_alloc`）。
- 不持锁，故不会因重入 snapshot/ack 造成锁死；但它与既有 `after_take_hook/fault_hook` 同属测试 seam：若配置为调用 `stop()` 仍可能 self-join。属测试专用边界（P3），生产默认空。

## 5. 红绿证据（本轮独立重跑）

- **独立红灯**：将旧顺序（标量先写、再 Boundary 拷贝、均持 state 锁）复制到临时目录的源码副本，独立构建执行——**5/6 failed**（`:256` append 第 1 prepare、`:285` append 第 2 prepare、`:260` sync prepare、`:1107` 已有 durable 后 sync 失败），1 个 noop 正常路径通过。日志 `evidence-local/2026-12-06-m1d-c3d-p1-1-reaccept/independent-red.log`（exit 8）。
- **独立绿灯**：对仓库修复源码重新构建执行 P1-1——**6/6 passed**。日志 `…/independent-green.log`。
- 断言覆盖：完整 Boundary 与 sequence 一致（`last_written->last==written`、`last_durable->last==durable`）、前缀单调、`snapshot_version` 精确增量、无 durable ACK=NotDurable、旧 durable ACK=Accepted/Duplicate、新=Future、Fault 后 Admission 关闭且无空洞、原始异常经 `worker_exception_` 保留。非仅断言 Faulted。

## 6. 独立回归（本轮真实执行）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **538/538 PASS**；aggregate 536 / 0 failed / 95,906 | `…-reaccept-debug/`（exit 0） |
| Release CTest | **538/538 PASS**；aggregate 536 / 0 failed / 95,912 | `…-reaccept-release/`（exit 0） |
| MSVC ASan CTest | **538/538 PASS**；aggregate 536 / 0 failed / 95,896；stderr 0、无 marker；依赖 `clang_rt.asan_dynamic-x86_64.dll` | `…-reaccept-asan/`（exit 0） |

专项：P1-1 6/6、Worker 42/42、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker death 1/1；/W4 /WX 零告警。TSan 未运行（MSVC 无可用 TSan）。

## 7. 架构保护

C2 JournalWriter、JournalAdmissionQueue、JournalFile、CMake、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1、ADR001–010、PROJECT 01 均无 tracked diff。V1.1 `95EDF48D…7E2AF`；ADR006 `6E16EA…AF2E3`。

## 8. 残留风险

- **P0/P1：无。**
- **P2（既有）**：`stop_for` 超时后析构可能等待 OS I/O；无 self-join guard；测试 seam 位于生产 config。
- **P3**：`publish_prepare_hook` 同属测试 seam（默认空；误用可 self-join）；C2 `sync_durable` 内 `last_durable_=target` 拷贝理论上可抛，但异常时 Worker 直接 fail-closed、不发布共享 durable，且 C2 不在本轮范围；`snapshot_version` 为进程内标记非持久化证书；ACK 规则与 C2 重复；TSan 未执行。

## 9. 最终回答

1. P1-1 是否真实消除？**是**（共享前缀写仅在锁内 nothrow commit；prepare 失败零共享修改）。
2. 所有 Published Boundary 是否异常原子？**是**（sequence+Boundary+version 同临界区一并提交）。
3. Prepare 移到锁外是否安全？**是**（唯一 Worker 线程、输入稳定、无其他发布者、无锁序反转）。
4. 是否引入新竞态？**否**。
5. ACK 与 C2 是否仍等价？**是**（优先级/语义/差分/零 I/O 未变）。
6. Fault close-first 是否保持？**是**（`fail_closed` 先关 Admission 再置 Faulted）。
7. 红绿证据是否可信？**是**（本轮临时副本独立复现 5/6 红，仓库修复源码 6/6 绿，断言覆盖完整 Boundary/version/ACK）。
8. Debug/Release/ASan 是否全部通过？**是**（538/538 × 3）。
9. 是否仍存在 P0/P1？**无**。
10. 是否建议 C3-D 正式封板？**建议**（P1-1 已消除；P2/P3 不阻断封板）。

**结论：PASS**（表示具备 C3-D 正式封板条件；本报告不自行宣布封板，不进入 C3-E）。
