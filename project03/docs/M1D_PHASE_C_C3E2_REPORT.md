# M1D Phase C C3-E2 Report: In-Process Fault Matrix

日期：2026-12-06（Asia/Tokyo）。本轮按 `M1D_PHASE_C_C3E_CONTRACT.md` 补齐进程内确定性故障矩阵；仅改测试与 test-only I/O，未改生产源码/CMake/C2/C3-D 语义，未 commit/push/reset/clean，未进入 C3-E3/E4。

## 1. 基线 / 工作区

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 本轮改动：`project03/tests/journal_worker_tests.cpp`（+14 用例 + test-only FakeIo/Win32FaultIo 扩展）。`journal_worker.hpp/.cpp`、death probe/test 的未提交差异为 C3-D P1-1 与 C3-C 历史成果，本轮未再修改。
- protected tracked diff 为空：C2 Writer/Admission/File、Core/OMS/Risk/Funds、CMake、V1.1、ADR001–010。
- 源码清单 `77162900…52b8d`（Debug/Release 同源）。

## 2. E2-A～E2-E 覆盖

### E2-A Admission / Queue / 预算
- 复用 `queue_full_is_not_bypassed`、`admission_stop_latch_interleaving`、`fault_hook_admission_window_is_closed`、admission 16 专项。
- 新增 `e2_admit_take_complete_budget_interleaving`：worker 持 in-flight 时 Owner admit；断言 `in_flight=1/queued=1`、wire/memory 双预算分别及合计 ≤ max；释放后 queued/in-flight/wire/memory 全 0，written=durable=2。
- 新增 `e2_fault_with_queued_residue_stop_bounded`：3 批入队，batch2 写失败；produced=3、written=durable=1、queued 残留=1、in-flight=0；Admission 关闭、无序号空洞（batch4 未消耗）；ACK 仅 batch1；重复 stop 不重复 close，残留有界且可解释。
- 说明：double/forged complete、多 in-flight 乱序由 admission 专项覆盖；worker 单 in-flight、complete 单次调用，无重复释放路径。

### E2-B Append / Write
- 复用 `write_failure_is_fail_closed`、`bad_alloc_is_fail_closed`、`unexpected_exception_is_observed`。
- 新增：`e2_short_write_completes`（每次 3 字节短写最终完成，durable=1，文件字节=header+batch）、`e2_zero_progress_write_fault`（持续 0 进度→ZeroProgress→WriteFailed，written/durable=0）、`e2_partial_write_then_fail_fault`（写 3 字节后硬失败，fault.io / io_error=9，文件仅 header+3 字节）、`e2_io_write_runtime_exception_maps_to_fault`（io 非 bad_alloc 异常被 JournalFile 映射为 WriteFailed，不是 exception_ptr）、`e2_hook_bad_alloc_exception_preserved`（Worker per-item catch，`stop().exception` 重抛为 `bad_alloc`）。

### E2-C Sync
- 复用 `flush_failure_does_not_publish_durable`、`stop_for_timeout_then_join`、`final_sync_is_noop_after_per_batch_sync`。
- 新增：`e2_flush_exception_is_fail_closed`（flush 抛 bad_alloc / runtime 均→SyncFailed，written=1、durable=0、`stop().exception` 为空）、`e2_sync_failure_snapshot_and_ack`（batch2 sync 阻塞期快照 written=2/durable=1，ACK(1)=Accepted、ACK(2)=Future；失败后 durable=1、ACK(1)=Duplicate、ACK(2)=Future）。

### E2-D Fault / Stop / StopFor
- 复用 death test（3 场景 fail-stop）、`d3_ack_vs_fault_no_deadlock`、`d3_stop_preserves_durable_single_close`、`close_failure/unknown`。
- 新增：`e2_stop_for_timeout_while_blocked_in_write`（写阻塞→stop_for 超时 `timed_out/!joined/!closed/!ok`、close_calls=0；释放后 retry stop joined/closed、durable=1、ACK Accepted）、`e2_faulted_double_stop_stable`（Faulted 后两次 stop 稳定 !ok、close_calls=1）、`e2_fault_with_queued_residue_stop_bounded`。

### E2-E 真实 Win32 故障注入
新增 test-only `Win32FaultIo`（真实 `CreateFileW/WriteFile/FlushFileBuffers/CloseHandle`，注入点在调用边界，注入 `os_error` 使用 sentinel `0xE2E20001/2/3`）：
- `e2_win32_write_failure_real_file`：batch 写失败→WriteFailed，io_error=sentinel，文件仅 header，close=1，ACK=NotDurable。
- `e2_win32_flush_failure_real_file`：batch sync 失败→SyncFailed，written=1/durable=0，文件 header+batch 可解码，close=1，ACK=NotDurable。
- `e2_win32_close_failure_and_unknown_real_file`：CloseFailed / CloseUnknown 分类、os_error=sentinel、durable=1 保持、ACK=Accepted、close=1、`force_close` 清理真实句柄。

## 3. 新增确定性测试（14，全部 PASS）

`e2_admit_take_complete_budget_interleaving`、`e2_fault_with_queued_residue_stop_bounded`、`e2_short_write_completes`、`e2_zero_progress_write_fault`、`e2_partial_write_then_fail_fault`、`e2_io_write_runtime_exception_maps_to_fault`、`e2_hook_bad_alloc_exception_preserved`、`e2_stop_for_timeout_while_blocked_in_write`、`e2_flush_exception_is_fail_closed`、`e2_sync_failure_snapshot_and_ack`、`e2_faulted_double_stop_stable`、`e2_win32_write_failure_real_file`、`e2_win32_flush_failure_real_file`、`e2_win32_close_failure_and_unknown_real_file`。

全部使用 Gate/latch/受控阻塞/定点注入；无 sleep、无随机压力。证据 `evidence-local/2026-12-06-m1d-c3e2/e2-subset.log`（14/14，exit 0）。

## 4. 注入语义（准确）

- **短写**：io 返回 `true, written=3`，由 JournalFile 写循环消费；属正常完成，不是故障。
- **零进度**：io 返回 `true, written=0`，JournalFile 到达重试上限→`ZeroProgress`；sink 失败→Writer `WriteFailed`（`io_error=0`）。
- **部分写后失败**：先写 3 字节，再返回 `false, os_error=9`→`WriteFailed(9)`；不推进 written/durable。
- **io 异常**：JournalFile `catch(...)` 转为文件错误结果；Worker 看到 append/sync 错误，`exception_ptr` 为空。Worker per-item 异常路径另由 hook 抛 `bad_alloc` 验证，`exception_ptr` 保留。
- **Win32 注入**：注入失败在调用 OS 前返回 sentinel `os_error`；成功路径执行真实 Win32 调用。断言触发故障的 `fault.io_error` / `close_result.os_error` 等于 sentinel，可区分注入与真实 `GetLastError`。

## 5. 预算不变量

- `queued + in-flight` 批次数与 wire/memory 双预算均满足 `≤ max`；释放/drain 后全部归零。
- Fault 后：in-flight 归零、queued 残留 = admitted − 已取批次，保持有界且可审计；Admission 关闭；无序号空洞。
- 重复 stop 不改变 close 次数与残留；ASan 全量无泄漏报告。
- double/forged complete 与预算释放由 admission 专项覆盖（worker 不可伪造 token）。

## 6. Fault / Stop / StopFor

- StopFor 超时不被伪装为 Joined：`timed_out=true, joined=false, closed=false, ok=false`，且 `close_calls==0`；释放 I/O 后 retry stop → joined/closed。
- Worker 未退出前不 close 文件；Faulted 后 stop 稳定、close 一次、durable 不回退。
- 原始 Worker 故障：hook `bad_alloc` 经 `exception_ptr` 保留；io 异常按既有 JournalFile 边界映射为故障错误（非 exception_ptr），如实区分。
- 未观察 fault fail-stop death test 未回归。

## 7. Published Durable / ACK

- 写/刷失败不发布新 durable；旧 durable 保持；ACK 只接受已发布 durable，新 boundary 为 Future/NotDurable。
- sync 成功未发布窗口 ACK 不提前成功；发布后 Accepted；重复 ACK=Duplicate。
- close 失败/未知不影响已发布 durable 的 ACK（Accepted）与 durable 不回退。

## 8. 独立执行结果（真实退出码）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **552/552 PASS**；aggregate 550 / 0 failed / 96,185 | `evidence-local/2026-12-06-m1d-c3e2/`（exit 0） |
| Release CTest | **552/552 PASS**；aggregate 550 / 0 failed / 96,191 | `…-c3e2-release/`（exit 0） |
| MSVC ASan CTest | **552/552 PASS**；aggregate 550 / 0 failed / 96,175；stderr 0、无 marker；依赖 `clang_rt.asan_dynamic-x86_64.dll` | `…-c3e2-asan/`（exit 0） |

专项：E2 14/14、Worker 56/56、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 JournalFile 40/40、Ingress/Adapter 47/47、Worker death 1/1；/W4 /WX 零告警。TSan 未执行（MSVC 无可用 TSan）。

## 9. 未覆盖 / 不可验证（如实记录）

- 真实磁盘耗尽、突然断电、torn write 物理行为、文件系统崩溃一致性、硬件缓存落盘：**未验证**，本轮注入不代表这些物理事实。
- Worker 级 FinalSync 新故障在逐批 sync（`durable==written`）下不可达，源码路径证明为 no-op；未人为制造。
- encode OOM 无 throwing-allocator seam；completion-token failure、CounterExhausted(worker 级) 公开路径不可达（单 in-flight、uint64 max），由 admission/C2 层覆盖或类型证据说明。
- stop_for 后析构仍可能在真实永久挂起 OS I/O 时无界等待（P2）；本轮用可控阻塞+释放验证，不宣称真实 OS 挂起可解除。

## 10. 风险与建议

- **P0/P1：无。**
- **P2**：`stop_for` 真实 OS 挂起析构阻塞；无 self-join guard；测试 seam 位于生产 config；真实介质/掉电不可验证；TSan 未执行。
- **P3**：ACK 规则与 C2 重复；`snapshot_version` 非持久化证书；`Win32FaultIo` 仅注入调用边界。
- **建议进入 C3-E3**：是。E2 已补齐进程内确定性与真实 Win32 边界故障；崩溃/重启可观察事实仍属 E3。

**结论：PASS**（E2 实施与验证完成；不自动封板 C3-E，不进入 E3/E4）。
