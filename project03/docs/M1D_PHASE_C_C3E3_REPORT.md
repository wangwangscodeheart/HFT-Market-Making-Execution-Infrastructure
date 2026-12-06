# M1D Phase C C3-E3 Report: Async Crash Windows & Restart Observability

日期：2026-12-06（Asia/Tokyo）。本轮仅新增 test-only 子进程崩溃 probe、崩溃专项测试与 CMake 测试注册；未改生产持久化语义/C2/C3-D/Admission/Core/OMS/Risk/Funds/V1.1/ADR，未 commit/push/reset/clean，未进入 C3-E4。

## 1. 基线 / 修改文件

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 本轮新增：`tests/journal_worker_crash_probe.cpp`、`tests/journal_worker_crash_tests.cpp`；`CMakeLists.txt` 仅新增 test-only probe target + 测试源注册 + 构建依赖。
- `journal_worker.hpp/.cpp`、death probe/test 的差异为 C3-D P1-1 / C3-C 历史成果，本轮未改。
- protected source/ADR tracked diff 为空；V1.1 `95EDF4…7E2AF`，ADR006 `6E16EA…AF2E3`。源码清单 `28c8c1af5dfe3f243eee3bdd2e80ed46953297599e211c6435220dd1e00bb3f5`（Debug/Release 同源，对应最终交付树）。

## 2. 子进程隔离与崩溃方式

- `CreateProcessW`（`CREATE_NO_WINDOW`）启动独立 `p03_journal_worker_crash_probe.exe`，每个场景使用专属临时文件与 `.phase` 标记文件。
- 子进程在真实检查点写 marker 后 `Sleep(INFINITE)`；Parent 轮询 marker（10ms 轮询仅为等待，marker 本身是检查点证据），随后 `TerminateProcess(...,0xC3E0)` 并 `WaitForSingleObject`，确认退出码后再只读打开文件。
- 子进程**不调用 stop/join**、不做正常析构/Close；这是进程级强制终止，不是内核崩溃、设备掉电或物理断电。
- 10s 超时保护；不得触碰其他进程；父进程等待子进程退出后才读取文件。

## 3. 只读扫描范围

Parent 使用生产 decoder（未放宽校验、非生产 Recovery Scanner）：
- `decode_journal_file_header`：magic/version/length/CRC、Journal identity、WriterEpoch。
- `decode_journal_batch`：batch magic/version/length、record CRC、trailer CRC、identity/epoch、sequence。
- 连续前缀：`batch+1`、`previous_last==上一 last`；遇到第一个解码错误即停，记录停止 offset 与错误；不把不完整尾部计为完整 Batch。
- 明确：此扫描是只读前缀观察，不是 RecoveryCertificate，不重建 ACK，不授予发送。

## 4. 崩溃窗口事实矩阵

格式常量：header=192B；单记录（4B payload）batch=308B；完整文件=500B。

| 场景 | 崩溃前检查点 | 文件最终大小 | 可解析完整前缀 | 不能从文件证明 | 结果 |
|---|---|---|---|---|---|
| admission_only | Admission 成功；worker 阻塞在 take 前 | 192 | 0 batch | 该 batch 曾被接受/存在 | PASS |
| partial_record | worker 写入部分 record 后阻塞 | 405 | 0 batch（stop@192，Truncated/Checksum） | 半记录不是完整 batch | PASS |
| partial_trailer | record 完整、trailer 部分后阻塞 | 446 | 0 batch（stop@192） | 部分 trailer 不可信 | PASS |
| batch_written_no_sync | 整批 WriteFile 返回；batch FlushFileBuffers **未调用** | 500 | 1 batch（batch1/last1） | sync 成功/durable；可解码≠已同步 | PASS |
| synced_before_publish | batch FlushFileBuffers **已成功返回**；publish 前阻塞 | 500 | 1 batch | 已发布 Snapshot 在崩溃后存在 | PASS |
| durable_published_no_ack | processed=1（Durable 已发布）；未 ACK | 500 | 1 batch | ACK 状态；发布快照在崩溃后存在 | PASS |
| acked_then_crash | Owner ACK=Accepted；ACK 零额外 I/O | 500（与上行字节完全相同） | 1 batch | 文件内 ACK；ACK 不是持久化标记 | PASS |
| queued_residue | batch1 已写；batch2 已 take 未写；batch3 排队 | 500 | 1 batch（仅 batch1） | batch2/3 存活 | PASS |

关键结论：文件可解码只证明“重启后可读前缀”，不证明 FlushFileBuffers 成功；`sync` 成功与“Durable 已发布”是进程内事实，崩溃后不可恢复；Owner ACK 不产生任何文件字节，重启后不可恢复，也不是 RecoveryCertificate。

## 5. 新增确定性用例（8，全部 PASS）

`JOURNAL_WORKER_crash_admission_only`、`_partial_record`、`_partial_trailer`、`_batch_written_no_sync`、`_synced_before_publish`、`_durable_published_no_ack`、`_acked_then_crash_adds_no_bytes`、`_queued_residue_lost`。

- `acked_then_crash` 与 `durable_published_no_ack` 使用同一 batch/header 的不同文件，断言两者字节完全相等 → ACK 未写入任何持久化字节。
- 每个场景断言 header identity/epoch 与 batch identity 一致；partial 场景断言 0 完整 batch 与停止位置/错误；`queued_residue` 断言文件仅含 batch1。

证据：`evidence-local/2026-12-06-m1d-c3e3/e3-subset.log`（8/8，exit 0）。

## 6. 独立执行结果（真实退出码）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug CTest | **560/560 PASS**；aggregate 558 / 0 failed / 96,268 | `evidence-local/2026-12-06-m1d-c3e3/`（exit 0） |
| Release CTest | **560/560 PASS**；aggregate 558 / 0 failed / 96,278 | `…-c3e3-release/`（exit 0） |
| MSVC ASan CTest | **560/560 PASS**；aggregate 558 / 0 failed / 96,262；stderr 0、无 ASan marker | `…-c3e3-asan/`（exit 0） |

- ASan Parent `p03_tests.exe` 与子进程 `p03_journal_worker_crash_probe.exe` 均依赖 `clang_rt.asan_dynamic-x86_64.dll`；子进程 stderr 汇入 ctest stderr，0 字节。
- 专项：E3 crash 8/8、Worker 64/64、C2-D crash 9/9、C1 file 40/40、Admission 24/24、Queue+Wake 10/10、Ingress/Adapter 47/47、Worker death 1/1；/W4 /WX 零告警。TSan 未执行（MSVC 无可用 TSan）。

## 7. 未覆盖 / 不可证明

- 真实内核崩溃、突然断电、torn write 物理行为、文件系统崩溃一致性、硬件缓存落盘：**未验证**。
- 生产使用 `FILE_FLAG_WRITE_THROUGH`，进程终止后文件可读；本轮不据此声称断电安全，仅以 `FlushFileBuffers` 成功作为已批准 Windows 同步契约证据。
- 没有持久化 ACK 通道；重启后无法恢复 Owner ACK，也无 RecoveryCertificate/发送授权。
- 未实现 Recovery Scanner / JournaledDispatchGate。

## 8. 风险

- **P0/P1：无。**
- **P2**：stop_for 真实 OS 挂起析构阻塞；无 self-join guard；测试 seam 在生产 config；真实介质/掉电不可验证；TSan 未执行。
- **P3**：ACK 规则与 C2 重复；`snapshot_version` 非持久化证书；崩溃 probe 仅进程级终止。

## 9. 结论

进程级崩溃窗口均真实、确定、可复现；重启仅以文件为输入；不完整尾部不被计为完整 Batch；可解码不等于已同步 Durable；队列残留与 Owner ACK 均不可从文件恢复，也未伪造。**具备进入 C3-E4 的条件。**

**PASS**（C3-E3 阶段完成；不自动封板 C3-E，不进入 C3-E4）。
