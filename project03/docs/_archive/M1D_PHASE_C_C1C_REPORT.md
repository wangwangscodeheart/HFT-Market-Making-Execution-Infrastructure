# M1D Phase C C1-C Report

日期：2026-12-05（Asia/Tokyo）。本轮只实施 C1-C 子进程故障验证；未进入 C2/C3/C4，未修改生产 JournalFile，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- C1-B/R1–R4 成果保留；CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无改动。

## 2. Child-process 设施与协议

新增：

- `project03/tests/journal_file_crash_probe.cpp`
- `project03/tests/journal_file_tests.cpp` 中的 `JOURNAL_FILE_CHILD_*` 四项测试和父进程控制器
- `project03/CMakeLists.txt` 中的 `p03_journal_file_crash_probe` helper 与 `p03_tests` 依赖

Child probe 链接生产 `p03_persistence`，通过公开 `JournalFileOptions::io` seam 注入一个包装真实 Windows API 的 `ChildIo`，因此调用的是生产 `JournalFile::create_new` 路径，而不是第二套 JournalFile 实现。

协议：

1. 子进程在目标阶段写 phase 文件并 `Sleep(INFINITE)`。
2. 父进程轮询 phase 文件，设置 10 秒超时；同时检查子进程是否提前退出。
3. 父进程确认阶段后调用 `TerminateProcess(..., 0xC1C0)`。
4. 父进程 `WaitForSingleObject`，校验退出码为 `0xC1C0`，关闭进程/线程句柄。
5. 父进程再用正式 `decode_journal_file_header` 和 `JournalFile::create_new` 检查残留文件。

这不是仅靠 sleep 猜进度；phase 文件是受控阶段协议，超时和进程句柄均有清理。每个测试使用独立临时目录，避免测试间状态污染。

## 3. 四类真实进程退出场景

### 3.1 CREATE_NEW 后立即退出

阶段：`created`。子进程在 `CreateFileW(CREATE_NEW)` 成功后、Header 写入前报告并阻塞，父进程强制结束。

父进程观察：

- 文件存在，长度 **0B**。
- `decode_journal_file_header` 返回 `Truncated`。
- 不存在有效 Header，更不存在 Ready 状态。
- 再次 `JournalFile::create_new` 返回 `FileAlreadyExists`。
- 文件长度仍为 0B，未被覆盖、截断或修复。

### 3.2 Header 部分写入后退出

阶段：`partial`。子进程用真实 `WriteFile` 写入 64B，然后报告并阻塞，未调用 Flush。

父进程观察：

- 文件长度 **64B**。
- 64B 与 `encode_journal_file_header` 的前缀逐字节一致。
- `decode_journal_file_header` 返回 `Truncated`。
- 再次 CREATE_NEW 返回 `FileAlreadyExists`，文件长度仍为 64B。

### 3.3 Header 完整写入但 Flush 前退出

阶段：`header_written`。子进程用真实 `WriteFile` 完整写入 192B，在 `ChildIo::write` 返回前报告并阻塞；因此生产 `JournalFile` 尚未进入 Flush 路径。

父进程观察：

- 文件长度 **192B**。
- 内容与正式编码 Header 完全一致。
- 正式解码成功：journal identity、created epoch、limits、CRC 均正确。
- 没有任何证据表明 Flush 已执行；phase 是 `header_written`，不是 `flushed`。
- 再次 CREATE_NEW 返回 `FileAlreadyExists`，文件长度仍为 192B。
- 读回成功不等于 durable；本轮不宣称掉电安全。

### 3.4 Flush 成功后退出

阶段：`flushed`。子进程真实调用 `FlushFileBuffers`，确认返回成功后才报告并阻塞，父进程再强制结束。

父进程观察：

- 文件长度 **192B**。
- 内容与正式编码 Header 完全一致。
- 正式解码成功。
- 可证明子进程在报告前已观察到 `FlushFileBuffers` 成功返回。
- 只能证明同步调用成功及进程退出后的读回；不能证明真实掉电安全。

## 4. 文件完整性与身份

四个场景的父进程都使用正式：

- `decode_journal_file_header`
- `encode_journal_file_header`
- `JournalFile::create_new`
- `journal_file_header_size`

完整 Header 场景验证：

- 192B 固定长度。
- journal identity：`c1c.child.journal`。
- created writer epoch：1。
- limits：`journal_max_record_payload` / `journal_max_batch_bytes`。
- CRC32 与 zero-padding/flags 由正式解码器验证。

不足 192B 的场景明确返回 `Truncated`，没有用“读取成功”推断完整性。

## 5. 验证矩阵

| 验证 | 结果 |
|---|---|
| C1-C 子进程专项 | **4/4**（Debug/Release/ASan） |
| C1-B + C1-C `JOURNAL_FILE_*` | **32/32** |
| Debug 全量 CTest | **434/434**；p03_tests 433 cases / 0 failed / 94,587 assertions |
| Release 全量 CTest | **434/434**；同 aggregate |
| MSVC ASan 全量 CTest | **434/434**；exit 0；33.23s；stderr 0 字节；无 ASan marker |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Phase B/C0 | **32/32** |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 ASan runtime、Debug CRT、UCRT；未永久修改系统 PATH。子进程继承该环境并通过 phase 协议结束；未出现 ASan 报告。

测试后检查无残留 `p03_journal_file_crash_probe` 进程。

## 6. 资源、残留与清理

- 子进程正常路径由父进程强制终止并 Wait，进程/线程句柄关闭。
- 文件句柄由子进程 OS 清理；父进程只读残留文件。
- 残留文件按契约保留，不自动删除、覆盖、截断、reopen、repair。
- 每次父进程再次 CREATE_NEW 都被拒绝，证明没有自动恢复或覆盖。
- 测试临时目录在测试对象析构时清理；这是测试清理，不是生产删除行为。

## 7. 风险与限制

- **P0/P1：无新增。**
- P2（沿用 C1-B）：`CloseUnknown` 在 seam 于底层 close 前抛异常时可能留下未关闭 HANDLE；当前不重试以避免误关闭 OS 复用 HANDLE，真实 Win32 close 不抛异常。
- 未验证真实掉电、断电后磁盘介质状态、文件系统元数据持久化。
- 未验证 TSan；C1-C 无线程，ASan 不能替代 TSan。
- 未实现/未宣称 Batch Commit、durable/acknowledged、Writer Thread、Recovery、RecoveryCertificate、JournaledDispatchGate、发送资格。
- 子进程终止证明的是进程退出后的磁盘读回，不是崩溃恢复或 WAL 持久化。

## 8. 最终回答

1. CREATE_NEW 后进程退出：留下 0B 残留文件，不是有效 Header。
2. 部分 Header 写入退出：留下与 64B Header 前缀完全一致的残留文件，解码为 `Truncated`。
3. 完整 Header 未 Flush 退出：留下 192B 可解码 Header，但没有任何 Flush 证据，不能称为 durable。
4. Flush 成功后退出：FlushFileBuffers 成功返回且进程退出后可读回、可解码；仍不能证明真实掉电安全。
5. 是否误判完整性或同步状态：没有；长度不足用 `Truncated` 拒绝，完整但未 Flush 只作为字节证据，不推断 Ready/durable。
6. 是否误覆盖/自动修复/误恢复：没有；所有场景同路径 CREATE_NEW 均返回 `FileAlreadyExists`，文件字节保持不变。
7. 是否新增 P0/P1：没有。
8. C1 是否具备整体最终验收条件：**具备**；C1-C 通过，C1 可作为整体申请最终独立验收。

## 9. Git 状态

- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- C1-C 测试/CMake/报告仍未提交。
- 受保护架构文件无 diff。
- 未 commit、push、reset、clean。

## 10. 证据

- `project03/evidence-local/2026-12-05-m1d-c1c-debug-01/`
- `project03/evidence-local/2026-12-05-m1d-c1c-release-01/`
- `project03/evidence-local/2026-12-05-m1d-c1c-asan-01/`
- `project03/evidence-local/2026-12-05-m1d-c1c/checksums.sha256`
- 已有 C1-B/R1–R4 证据保持不变。

**PASS**：C1-C 通过，C1 具备整体最终独立验收条件；不自动进入 C2。
