# M1D Phase C C2-D Report: Real Process Exit Windows (C2-D1/C2-D2/C2-D3)

日期：2026-12-05（Asia/Tokyo）。本轮完成 D1–D7；C2-D3 的 Release/ASan 全量与故障矩阵收口尚未执行。未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1/ADR、Core/OMS/Risk/Funds/LocalDispatchGate 未修改。
- 复用 C1 child-process 模式；C2 child probe 不重写 M1C death-test 框架。

## 2. 测试设施

- `project03/tests/journal_commit_crash_probe.cpp`
- `project03/tests/journal_commit_tests.cpp` 的 `JOURNAL_C2D_*`
- `project03/CMakeLists.txt` 的 `p03_journal_commit_crash_probe`

Child probe 链接生产 `p03_persistence`，真实使用：

- `JournalFile::create_new`（真实 CreateFileW/Header/Flush）；
- `JournalFileSink`（真实 WriteFile/FlushFileBuffers）；
- `JournalWriter::append`、`sync_durable`、`acknowledge`；
- `LimitedSink` 仅限制写入字节数，不替代真实文件路径；
- D6 使用 `CountingIo` 包装真实 Win32 I/O，统计 WriteFile/FlushFileBuffers。

协议：目标操作完成后写 phase 文件；父进程 10 秒轮询、检测提前退出、`TerminateProcess(0xC2D0)`、Wait、校验退出码、正式解码残留文件；每个测试独立路径，测试后无残留 child。

## 3. D1–D4（C2-D1）

Batch 编码大小：208B Header + 32B RecordHeader + 4B payload + 64B Trailer = **308B**。

- **D1**：Header 后退出，文件 **192B**；Header 正式解码成功；无 Batch；同路径 CREATE_NEW 拒绝。
- **D2**：Batch 前缀 **213B** 后退出，文件 **405B**；前缀与正式编码一致；Batch 解码 `Truncated`。
- **D3**：BatchHeader+Records 完整、Trailer 10B 后退出，文件 **446B**；Batch 解码 `Truncated`。
- **D4**：完整 Batch **308B**、Flush 前退出，文件 **500B**；Batch 正式解码成功；child 在 `append` 返回后、`sync_durable` 前退出；不宣称 durable。

## 4. D5：Flush 成功后、ACK 前退出

- 真实创建 Journal、完整 Batch、`sync_durable` 成功。
- child 验证 `synced=true`、`durable==written`、`acknowledged==0` 后才发布 `synced_before_ack`。
- 父进程读取文件 **500B**；Header/Batch 正式解码成功，boundary last=1。
- 可证明 child 观察到同步成功；不能证明真实掉电安全。
- 无 Owner ACK；不能从文件重建 acknowledged。
- 同路径 CREATE_NEW 拒绝，文件字节不变。

## 5. D6：Owner ACK 成功后退出

- D6 使用真实 CountingIo 统计 WriteFile/FlushFileBuffers。
- 完整 Batch、sync 成功、Owner ACK Accepted、acknowledged=1 后发布 `acknowledged`。
- ACK 前记录计数；ACK 后计数不增加；child 仅在校验通过后发布 phase。
- 父进程读取文件 **500B**，与 D5 文件字节完全一致；Batch 正式解码成功。
- ACK 未写入 Journal；退出后不能仅根据文件恢复 acknowledged。
- 同路径 CREATE_NEW 拒绝，文件字节不变。

**D5/D6 文件相同：** 两者都等于正式 `FileHeader + Batch` 的 500B 字节序列。

## 6. D7：Group Commit 退出窗口

三 Batch A/B/C 各 **308B**。

### D7-A：A/B/C 完整写入、Flush 前退出

- child append A/B/C 后发布 `group_before_sync`；未 sync。
- 文件 **1116B**（192 + 3×308）。
- 父进程正式解码三个连续 Batch，BatchNo 1/2/3、sequence 连续、CRC 正确。
- 可读完整 Batch，不宣称 durable。

### D7-B：Group Commit sync 成功后退出

- A/B/C 完整 written，一次 `sync_durable` 成功，durable=3，ack=0。
- child 发布 `group_synced`。
- 文件 **1116B**，与 D7-A 字节相同。
- 父进程解码三个连续 Batch；可证明 child 观察到 sync 成功；不能证明真实掉电安全。

### D7-C：A/B 完整、C 部分写入

- A/B 完整写入并成功 sync（durable=2）；随后 C 只写入 **213B**。
- child 发布 `group_partial_tail`；未对 C 执行 sync。
- 文件 **1021B**（192 + 308 + 308 + 213）。
- 父进程解码 A/B 成功；C 解码 `Truncated`；C 未计入完整 Batch 前缀。
- 同路径 CREATE_NEW 拒绝；文件字节不变；不通过重新同步部分尾部获得新 durable。

## 7. 恢复语义边界

本轮只证明真实 Windows 文件残留、Batch 结构/CRC、child 观察到的 sync/ACK 阶段。

不证明：

- 真实掉电/介质持久性；
- ACK 持久化或可从文件重建；
- recovered prefix、RecoveryCertificate；
- 截断、修复、重放或恢复后发送；
- 完整且 CRC 正确的 Batch 能单独证明写入前 Flush 成功。

## 8. 测试结果

| 验证 | 结果 |
|---|---|
| C2-D 专项 | **9/9** |
| C2-C 回归 | **50/50** |
| C1 file-related | **40/40** |
| Phase B/C0 + Writer | **61/61** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **480/480** |
| Debug aggregate | 479 cases / 0 failed / 94,993 assertions |
| Release 全量 CTest | **480/480** |
| Release aggregate | 479 cases / 0 failed / 94,993 assertions |
| MSVC ASan 全量 CTest | **480/480**；exit 0；37.15s；stderr 0 字节；无 ASan marker |

Release/ASan 已在 C2-D3 执行；ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行。

## 9. 子进程清理

- 退出码 `0xC2D0` 由父进程校验。
- WaitForSingleObject 后关闭进程/线程句柄。
- 测试后无残留 `p03_journal_commit_crash_probe`。
- Journal 文件保留供父进程验证；临时目录由测试清理。

## 10. 风险与未完成

- 真实掉电安全未验证。
- ACK 不持久化；C2-D 不生成 recovered prefix 或发送资格。
- `CloseUnknown` P2 沿用 C1/C2-B。
- TSan 未执行。
- D6 零 I/O 计数覆盖真实 Win32 路径，但仍不是掉电证据。
- Recovery Scanner、RecoveryCertificate、Writer Thread、bounded queue、Dispatch Gate 均未实现，属于后续阶段。

## 11. Git 状态

- HEAD 不变；C2-D 测试/CMake/report 未提交。
- `git diff --check` 干净；受保护架构文件无 diff。
- 证据：`project03/evidence-local/2026-12-05-m1d-c2d3/`

**C2-D3 结论：PASS（具备 C2-D 最终独立验收条件）**；不等于 C2 整体封板，不自动进入 C3/C4 或 Phase D/E。
