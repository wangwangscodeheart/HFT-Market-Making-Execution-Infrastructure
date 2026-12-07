# M1D-R2B2A · P2 结果语义最小修复报告

日期：2026-12-07。任务编号：`M1D-R2B2A-P2-RESULT-SEMANTICS-FIX`。

本轮只修复最终独立验收发现的两个 P2 结果语义问题（P2-1 Stopped 后 submit 伪装成功、P2-2 Decision Durable+ACK 后 Digest 失败抹除既有事实）。未重新开发 Coordinator，未改变 Write-Ahead 顺序，未修改已封板 C1/C2/C3 生产源码，未实现 R2-B3/B4，未 commit/push/reset/clean，未创建 Worktree。

**结论：PASS。两个 P2 均已消除，未发现新增 P0/P1。**

## 1. 最新 Git 状态

- 仓库：`D:\HFT Market Making & Execution Infrastructure`；分支 `main`；HEAD = `104fb5e6c00234ef8901235a72896035804a2c77`（与交接一致）。
- `git diff -- project03/src project03/include` 为 **0 字节**：已封板 C1/C2/C3、JournalWorker/Writer/File/Admission/Codec/CoreLoop 均无 tracked 修改。
- 本轮实际改动仅限未跟踪的 Coordinator 候选文件与新增报告/证据：
  - `project03/include/p03/journal_coordinator.hpp`
  - `project03/src/journal_coordinator.cpp`
  - `project03/tests/journal_coordinator_tests.cpp`
  - `project03/docs/M1D_R2B2A_P2_RESULT_FIX_REPORT.md`（本文件）
  - `project03/evidence-local/2026-12-07-m1d-r2b2a-p2-fix/`
- 工作区既有的 tracked 修改仍为上一轮遗留，本轮未触碰：
  - `project03/CMakeLists.txt`、`project03/docs/M1D_PHASE_C_C3D_CONTRACT.md`、`project03/tests/journal_worker_tests.cpp`（`3 files changed, 125 insertions(+), 6 deletions(-)`，与交接一致）。
- 未跟踪交接文件（验收/报告/.idea/test_header_compile.cpp）原样保留。未删除任何历史证据。

## 2. P2-1：Stopped 后 submit 返回成功语义

### 2.1 源码根因

修复前 `submit` 把 `Faulted` 与 `Stopped` 合并在同一早退分支：

```cpp
if (state_ == Faulted || state_ == Stopped)
    return make_result(last_error_, state_, 0, 0, 0);
```

clean shutdown 成功时 `shutdown()` 只置 `state_=Stopped`，`last_error_` 仍为 `None`。因此正常停止后的提交返回 `error=None`，把“未执行”伪装成成功。

### 2.2 修复

- 新增 `CoordinatorError::Stopped`（追加在枚举末尾，值 35；不重编号既有值）。
- 拆分 `Faulted` 与 `Stopped` 分支：`Faulted` 仍返回真实 `last_error_`；`Stopped` 明确返回 `CoordinatorError::Stopped`。
- 不修改 `state_`、`last_error_`、`next_event_seq_`、`last_completed_event_seq_`；不调用 Admission / ACK / `CoreLoop::step`；不重启 Worker。
- 正常停止不再被归类为 Worker Fault；未新增错误映射 switch（全局检索无 `CoordinatorError` switch，`/W4 /WX` 零告警确认兼容）。

### 2.3 修复前后返回值（真实探针）

```text
修复前（RED 断言失败）：after_stop_submit error=None(0), state=Stopped(9), seq=0, applied=false
修复后：
STOPPED after_stop_submit error=35 state=9 seq=0 ib=0 il=0 input_durable=0 input_ack=0
                             step_applied=0 decision=0 decision_durable=0 digest=0 digest_durable=0
STOPPED snap state=9 next=2 completed=1 admitted=3 durable=3 processed=3 unchanged=1
```

`error=35` 即 `CoordinatorError::Stopped`；`state=9` 保持 `Stopped`；Admission 前缀、durable、processed、业务 `event_seq` 全部未推进。

## 3. P2-2：Decision Durable+ACK 后 Digest 失败的事实丢失

### 3.1 源码根因

修复前 Decision durable+ACK 成功后会设置 `last_decision_boundary_` 与 `state_=DecisionDurable`；随后 StateDigest 任一失败路径调用 `make_result` 时只传入 `step_result`/`decision`/`state_digest`，未传 `decision_durable=true`，结果默认 `decision_durable=false`，与 `snapshot().last_decision_boundary` 矛盾。

同时 `StepExecutionResult` 没有显式的 Input/Step 阶段事实字段，成功阶段只能靠边界和副作用推断，无法在后续失败结果中稳定表达。

### 3.2 修复

- `StepExecutionResult` 新增三个只增不减的阶段事实：
  - `input_durable`
  - `input_acknowledged`
  - `step_applied`
- `submit` 内用局部事实变量记录每个阶段；`make_result` 增加对应参数；所有早退/异常/错误传播路径显式传递已成立的事实。
- Input ACK 成功后立即记录 `input_acknowledged=true`，即使随后 post-ACK liveness 复检失败也保留 ACK 事实（step 仍不执行）。
- Step 成功返回后立即记录 `step_applied=true`；Step 抛异常时保持 false 并返回 `StepError`。
- Decision durable+ACK 成功后 `decision_durable=true`。Digest 构建/编码/Admission/Durable/ACK 任一失败均保留 `decision_durable=true`、`state_digest_durable=false`，不伪造 Digest durable。
- 未修改 Write-Ahead 顺序；未重试 Step；未重复写 Decision；未回滚 CoreState；Faulted 后后续 submit 一律拒绝。

### 3.3 修复前后返回值（真实探针，Digest flush #5 故障）

```text
修复前（RED 断言失败）：decision_durable=false（Snapshot 已存在 last_decision_boundary）
修复后：
DIGEST submit error=10 state=8 seq=1 ib=2 il=2 input_durable=1 input_ack=1 step_applied=1
               step_result_applied=1 decision=1 decision_durable=1 digest=1 digest_durable=0
DIGEST snap state=8 error=10 decision_boundary=1 digest_boundary=0 completed=1 next=2
DIGEST after_fault_submit error=10 state=8 seq=0 ib=0 il=0 input_durable=0 input_ack=0
                             step_applied=0 decision=0 decision_durable=0 digest=0 digest_durable=0
```

真实阶段事实：

| 阶段 | 事实 | 证据 |
|---|---|---|
| Input Durable | 成立 | `input_durable=true`，`input_batch=2`，`input_last_sequence=2` |
| Input ACK | 成立 | `input_acknowledged=true` |
| Step | 已执行一次 | `step_applied=true`，`step_result.applied=true`，`last_completed_event_seq=1` |
| Decision Durable+ACK | 成立 | `decision` 存在，`decision_durable=true`，`last_decision_boundary` 存在 |
| StateDigest | 未 Durable | `state_digest` 已构建，`state_digest_durable=false`，`last_state_digest_boundary` 不存在 |
| 故障归类 | Digest 阶段 | `error=10 WaitDurableWorkerFaulted`，diagnostics `stage=state_digest_durable`；与 Decision 事实分离 |
| 后续 submit | 拒绝 | `error=10`，`event_seq=0`，所有阶段事实 false；`completed`/`next`/`processed`/`durable` 不变 |

`error=10`、`state=8` 为既有 `WaitDurableWorkerFaulted` / `Faulted`；Digest 失败通过 `stage=state_digest_durable`、`state_digest_durable=false` 与 Decision 已成立事实明确区分，未新增生产枚举。

## 4. 最小修改清单

1. `include/p03/journal_coordinator.hpp`
   - 新增 `CoordinatorError::Stopped`（末尾追加）。
   - `StepExecutionResult` 新增 `input_durable`、`input_acknowledged`、`step_applied` 三个默认 false 的阶段事实字段。
2. `src/journal_coordinator.cpp`
   - `submit` 拆分 Faulted/Stopped 早退。
   - `make_result` 透传阶段事实。
   - 所有 Input/Step/Decision/Digest 早退、异常捕获、错误传播路径显式保留已成立事实；Digest 失败保留 `decision_durable=true`。
3. `tests/journal_coordinator_tests.cpp`
   - 新增 `FailingFlushIo`（真实 Win32 I/O，确定性第 N 次 sync 失败）。
   - 新增 3 个确定性测试：clean stop 后 submit、Digest sync 故障、Digest take 故障。
4. 本报告与证据目录。

未修改：JournalWorker、JournalWriter、JournalFile、JournalAdmissionQueue、Business Journal 线格式、CoreLoop 业务语义、OMS/Risk/Funds、CMake、V1.1/ADR、PROJECT 01。

## 5. 确定性红绿测试

### 5.1 RED（旧结果组装逻辑，新增观察面已编译）

```text
FAIL JOURNAL_COORDINATOR_submit_after_clean_shutdown_is_rejected ...:764: check_a==check_b
FAIL JOURNAL_COORDINATOR_digest_sync_fault_preserves_decision_durable ...:809: result.decision_durable
FAIL JOURNAL_COORDINATOR_digest_take_fault_preserves_decision_durable ...:860: result.decision_durable
```

即：旧实现 Stopped 返回 None；Decision durable 事实在 Digest 失败后被报成 false。

### 5.2 GREEN

```text
PASS JOURNAL_COORDINATOR_submit_after_clean_shutdown_is_rejected checks=30
PASS JOURNAL_COORDINATOR_digest_sync_fault_preserves_decision_durable checks=31
PASS JOURNAL_COORDINATOR_digest_take_fault_preserves_decision_durable checks=16
```

新测试各重复 **100/100 PASS，0 fail**（Debug，最终源码）。

### 5.3 测试覆盖映射

| 要求 | 覆盖 |
|---|---|
| 1 正常 Stop 后 submit | `..._submit_after_clean_shutdown_is_rejected` |
| 2 Stopped 返回明确非成功错误 | 断言 `CoordinatorError::Stopped` |
| 3 Stop 后 Admission 次数不增加 | `admitted_sequence`/`durable`/`processed_batches` 不变 |
| 4 Stop 后 Step 次数为零 | `step_applied=false`、`last_completed_event_seq` 不变 |
| 5 Stop 后业务 event_seq 不推进 | `next_event_seq` 不变、结果 `event_seq=0` |
| 6 Decision Durable+ACK 后 Digest 编码失败 | **不可稳定注入**（见 §8） |
| 7 Digest Admission 失败 | **不可稳定注入**（见 §8） |
| 8 Digest Write/Sync 故障 | `FailingFlushIo` 第 5 次 flush 失败 |
| 9 Digest ACK 失败/无法确认 | **不可稳定注入**（见 §8） |
| 10 已有 Decision Durable 事实保留 | `decision_durable=true`、`last_decision_boundary` 存在 |
| 11 Digest 不被误报 Durable | `state_digest_durable=false`、无 digest boundary |
| 12 故障后继续 submit 被拒绝 | 结果 error=10、`event_seq=0`、状态 Faulted |
| 13 Step 不重复执行 | `last_completed_event_seq`、`processed_batches` 不变 |
| 14 Input/Decision/Digest 字段一致 | Input true/true、Step true、Decision true、Digest false |

所有测试复用既有 `after_take_hook` 与 `JournalFileIo` seam，无随机 sleep、无固定睡眠替代同步、未新增生产线程/无界队列。

## 6. 验证环境与命令

```powershell
cmake -S project03 -B <build> -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=<Debug|Release>
cmake --build <build> --config <Debug|Release> -- /m /v:minimal
ctest -C <Debug|Release> --output-on-failure
```

ASan：

```powershell
cmake -S project03 -B <asan> -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_BUILD_TYPE=RelWithDebInfo `
  -DCMAKE_CXX_FLAGS="/fsanitize=address /Zi" `
  -DCMAKE_EXE_LINKER_FLAGS="/INCREMENTAL:NO"
cmake --build <asan> --config RelWithDebInfo -- /m /v:minimal
$env:PATH="D:\新言的vs2022\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64;"+$env:PATH
$env:ASAN_OPTIONS="abort_on_error=1"
ctest -C RelWithDebInfo --output-on-failure
```

ASan 运行依赖：`clang_rt.asan_dynamic-x86_64.dll`（MSVC 14.44.35207 `bin\Hostx64\x64`）。TSan 不可用（当前 MSVC 无可用 TSan），本轮未执行 TSan。

## 7. 执行结果（本轮全新构建，未复用旧日志）

| 配置 | CTest | 进程内聚合 | 退出码 |
|---|---|---|---|
| Debug | **652/652 PASS** | cases 650 / failed 0 / assertions 97,718 | 0 |
| Release | **652/652 PASS** | cases 650 / failed 0 / assertions 97,732 | 0 |
| MSVC ASan (RelWithDebInfo) | **652/652 PASS** | cases 650 / failed 0 / assertions 97,728 | 0 |

- 测试数量由 649 增至 652（+3 个 P2 回归）；既有 649 全部保持通过。
- 专项（最终 Debug）：`JOURNAL_/BUSINESS_/ADMISSION/QUEUE/WAKE/WRITER/FILE/FORMAT` 组合 **273/273 PASS**；其中 Coordinator **40/40 PASS**（37 既有 + 3 新增）。
- 新 P2 用例各 **100/100 PASS**。
- `/W4 /WX`：Debug/Release/ASan 构建日志中 `warning C` = 0、`error C` = 0、`error LNK` = 0。仅有环境类警告 MSB8029（Temp 构建目录）与 ASan LNK4300（ASan 元数据导致忽略 `/INCREMENTAL`）。
- ASan：`asan-ctest.stderr` 与 `asan-aggregate.stderr` 均为 **0 字节**；日志无 `AddressSanitizer`/UAF/越界标记。

源码 SHA256（本轮最终）：

```text
3FCD9224460E49EBB7E1AF2503CA8A1DAA581A9CEC5B9193E02611B1E9C56EF6  src/journal_coordinator.cpp
DDBD6D6AD24C96D1F4F6DAB6BF511D3D86D954E882034607CC96EBA445C373B1  include/p03/journal_coordinator.hpp
5272852495118EA90E67DAF8493050F1DC8DB747DBB50C4547EB4A69F838C038  tests/journal_coordinator_tests.cpp
EDDDDA4590974C5B97643E5BF22016A7BFDA199AA66546FBB888F0DBA009E771  src/journal_worker.cpp   (未改，与验收一致)
500E6D40229BEBD0BAD7AB3277AC79F5454D673835AB4644262413E1F31DBE9B  src/core.cpp             (未改，与验收一致)
613FA547668F490A9EF52F5EF0013E22FE4CDF8D36E5A380D7827B8CC8F2F4C3  src/business_journal_codec.cpp (未改，与验收一致)
79600F5984402BF4DD2BEE6B39F6FCC5152567F9D86FFD197B2BDBB5737EFAAE  src/journal_admission.cpp (未改，与验收一致)
```

证据目录：`project03/evidence-local/2026-12-07-m1d-r2b2a-p2-fix/`（configure/build/ctest/aggregate/stderr、red/green、repeat-100、p2-result-probe、source-hashes、git 状态）。

## 8. 无法稳定注入的场景（限制记录）

不引入新生产 seam 的前提下：

- **Digest 编码失败**：`encode_business_state_digest` 为定宽写入，内部字段（`through_event_seq`、`core_sequence`、`canonical_size`、CRC、config digest、day、epoch）均由 Coordinator 生成，无非法组合；`canonical_state()` 无故障注入点。不可确定性触发。
- **Digest Admission 失败**：Coordinator 是唯一生产者且每批 admit 后同步等待 durable，Admission 队列在下次 admit 前必然排空；Admission 关闭/poisoned 意味着 Worker 已 fault/stop，无法在 Decision 成功 ACK 之后、Digest admit 之前稳定制造。按现有公开 API 不可达。
- **Digest ACK 失败**：Coordinator 用精确 durable boundary 与正确 identity/epoch ACK；在 durable wait 已成功且单生产者条件下 Worker ACK 必为 Accepted（或覆盖前缀的 Duplicate/Stale）。不可确定性触发。

上述三个场景的代码路径仍已按同一结果语义修复（`decision_durable=true`、`state_digest_durable=false`），但本轮未以测试伪装覆盖。可稳定覆盖的 Digest 故障（sync 故障、take 异常）已验证。

## 9. 缺陷分级

- **P0：无。** 未发现 TxInput 未 Durable 进入 step、错误 Boundary 放行、重复 step、Decision 失败后继续新事件、发送路径。
- **P1：无。** 无资源预算突破、真实可达死锁/UAF/双重释放、Worker 故障吞掉。
- **P2：本轮修复的两项已消除。**
- **P3（沿用/记录，未扩大范围）：**
  - StateDigest `core_sequence` 是“本步序号”还是“累计 core sequence”仍未定义；不影响 canonical CRC，R2-B3 设计必须先明确。
  - `shutdown()` 失败时仍未写入 `last_error_`；本轮 P2-1 只修正 Stopped 结果语义，未改 shutdown 失败分类。
  - Coordinator 等待期间阻塞 `snapshot/shutdown`（有界）与 OOM 异常未统一 Faulted 两项既有健壮性问题未在本轮处理。
  - Digest 编码/Admission/ACK 失败缺少确定性注入 seam（见 §8）。

## 10. 逐项回答

1. **P2-1 是否彻底消除？** 是。clean stop 后 submit 返回 `CoordinatorError::Stopped`，state 保持 Stopped，event_seq/Admission/Step/CoreState 均不推进，Worker 不重启。
2. **P2-2 是否彻底消除？** 是。Decision Durable+ACK 后 Digest 失败返回 `decision_durable=true`、`state_digest_durable=false`，Input/Step 事实保留，Digest 失败单独体现在阶段与 diagnostics；不重试 step、不重写 Decision、不伪造 Digest、不回滚 CoreState。
3. **是否保持 Write-Ahead 契约？** 是。未修改 TxInput→Admission→Durable→ACK→post-ACK→step→Decision→Digest 的顺序与判定。
4. **是否有新增 P0/P1？** 无。
5. **是否具备进入 R2-B3 设计的前置条件？** **具备。** 结果标志现在真实反映已发生的 Durable/ACK/Step 事实；B3 仍应以 Journal boundary/文件事实为权威，并先定义 StateDigest `core_sequence` 语义。
6. **是否进入 R2-B3/B4？** 否。按要求立即暂停。

## 11. 最终结论

**PASS。** 两个 P2 结果语义问题已最小修复并由确定性红绿测试、100× 重复、Debug/Release/ASan 全量矩阵与 `/W4 /WX` 零告警验证；未引入新 P0/P1，未改变已验收的 Write-Ahead 顺序，未自动进入下一阶段。
