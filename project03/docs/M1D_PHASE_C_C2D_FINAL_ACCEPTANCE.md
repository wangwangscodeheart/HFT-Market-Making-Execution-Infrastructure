# M1D Phase C C2-D Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做只读审查、独立测试重跑和本报告；未修改源码、测试、CMake、历史报告或证据，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无 tracked diff。
- C2-D3 SHA256 清单 19/19 通过。

## 2. D1～D7 证据复核

| 场景 | 实际长度 | 复核结果 |
|---|---:|---|
| D1 Header 后 | 192B | Header 正式解码成功；无 Batch |
| D2 Batch 部分 | 405B | 192 + 213B；Batch 解码 `Truncated` |
| D3 Trailer 部分 | 446B | 192 + 254B；Batch 解码 `Truncated` |
| D4 完整 Batch、Flush 前 | 500B | 完整 Batch 可解码；child 未 sync |
| D5 Flush 后、ACK 前 | 500B | sync 成功；ack=0 |
| D6 ACK 后 | 500B | 与 D5 字节相同；ACK 成功、无额外 I/O |
| D7-A 三 Batch、Flush 前 | 1116B | 三个连续 Batch 可解码；未 sync |
| D7-B Group Commit 后 | 1116B | 与 D7-A 字节相同；一次 sync 到 C |
| D7-C A/B 完整、C 部分 | 1021B | A/B 可解码；C `Truncated` |

所有测试均使用真实路径与独立临时目录；同路径再次 `JournalFile::create_new` 均返回 `FileAlreadyExists`，文件字节不变，无自动覆盖/修复/截断。

## 3. 阶段握手可靠性

- Child probe 链接生产 `p03_persistence`，真实调用 `JournalFile::create_new`、`JournalFileSink::write/sync`、`JournalWriter::append/sync_durable/acknowledge`。
- phase 只在目标操作成功后发布：
  - D1 Header 成功；
  - D2/D3 指定字节前缀写入成功；
  - D4 append 成功；
  - D5 sync 成功且 ack=0；
  - D6 ACK 成功且计数未变；
  - D7-A append A/B/C 成功；
  - D7-B sync 到 C 成功；
  - D7-C A/B sync 成功且 C 部分写入成功。
- 父进程轮询 phase，同时检测 child 提前退出；10 秒超时。
- 父进程 `TerminateProcess(0xC2D0)`、Wait、GetExitCode，并校验 `0xC2D0`。
- 测试后无残留 `p03_journal_commit_crash_probe`。
- 每个测试独立路径，phase 文件不复用；父进程读取的是 child 创建的原始 Journal。

## 4. 同步事实与文件字节

- D4 完整 Batch 可解码，但没有 Batch Flush 证据；不归类为 durable。
- D5 child 代码在 `sync_durable` 成功、durable=written、ack=0 后才发布 `synced_before_ack`；可证明当前进程观察到同步成功。
- D5 文件 500B；D6 文件 500B，逐字节相同。
- D6 使用真实 `CountingIo` 包装 Win32；ACK 前/后 WriteFile/FlushFileBuffers 计数不增加；ACK 未写入 Journal；退出后不能从文件恢复 acknowledged。
- D7-A/D7-B 文件均为 1116B 且字节相同；D7-B 的 phase 证明一次 sync 覆盖 A/B/C，D7-A 无 sync 证据。
- D7-C A/B 完整可解码，C 只写入 213B 并 `Truncated`；未对 C 执行 sync，不将 C 纳入完整前缀。

## 5. 前缀与故障状态

审查确认：

```text
0 <= acknowledged <= durable <= written <= produced
```

- written 只在完整 Batch 写入后推进。
- durable 只在成功 sync 后推进。
- acknowledged 只在合法 Owner ACK 后推进。
- sync/ACK 失败不推进对应前缀。
- Poisoned 后 append/sync 拒绝；已 durable boundary 仍可按契约 ACK。
- partial Batch/Trailer 不推进 written/durable。
- Group Commit 保持连续 boundary。
- 不通过磁盘扫描推断 sync 历史；不生成 recovered prefix、RecoveryCertificate 或发送资格。

## 6. 真实 I/O 与注入区分

- `JournalFile` 真实执行 `CreateFileW`。
- `JournalFileSink` 真实执行 `WriteFile` / `FlushFileBuffers`。
- `CountingIo` 包装真实 Win32 路径并计数。
- `LimitedSink` 只用于确定性限制写入字节数/阻塞，不替代真实文件写入。
- 故障注入与真实 Windows 文件行为在报告中分开描述。
- 不将 Flush 成功/进程退出读回宣传为真实掉电保证。

## 7. 独立测试结果

| 验证 | 结果 |
|---|---|
| C2-D 九项 | **9/9** |
| C2-C 专项 | **50/50** |
| C1 file-related | **40/40** |
| Phase B/C0 + Writer | **61/61** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Debug 全量 CTest | **480/480** |
| Debug aggregate | 479 cases / 0 failed / 94,993 assertions |
| Release 全量 CTest | **480/480** |
| Release aggregate | 479 cases / 0 failed / 94,993 assertions |
| MSVC ASan 全量 CTest | **480/480**；exit 0；36.37s；stderr 0 字节；无 ASan marker |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行；C2-D 无线程。

## 8. 风险分级

### P0

无。

### P1

无。

### P2

1. `CloseUnknown` 保守放弃 HANDLE 的 P2 风险沿用 C1/C2-B；不宣称绝对无泄漏。
2. `JournalFileSink`/`JournalWriter` 借用生命周期由调用方保证；测试不能消除所有悬空引用可能。
3. ACK 不持久化，进程退出后 acknowledged 丢失；不是 RecoveryCertificate。
4. 真实掉电/真实 FlushFileBuffers 故障未验证；文件可读或 CRC 正确不等于 durable。

### P3

1. TSan 未执行。
2. Recovery Scanner、Writer Thread、bounded queue、JournaledDispatchGate、发送资格未实现。
3. D6 零 I/O 计数覆盖真实 Win32 路径，但不是掉电证据。

## 9. 最终回答

1. D1～D7 证据是否真实可信：**是**；真实文件、正式编码/解码、独立路径、退出码和阶段证据一致。
2. 退出阶段握手是否可靠：**是**；操作后发布、超时、提前退出检测、TerminateProcess、退出码校验、无残留 child。
3. 完整 Batch 与部分尾部处理是否正确：**是**；D2/D3/D7-C 均为 `Truncated`，未计入完整/durable 前缀。
4. Flush 成功与文件可解码是否严格区分：**是**；D4 可解码但未 sync，D5/D7-B 有明确 sync 成功 phase。
5. ACK 是否保持进程内语义：**是**；D6 文件与 D5 相同，ACK 不写盘、不可从文件重建。
6. Group Commit 是否符合连续提交契约：**是**；D7-A/B 文件相同，D7-B 一次 sync 覆盖 A/B/C，D7-C 不越过 partial C。
7. 是否存在新增 P0/P1：**无**。
8. C2-D 是否具备最终验收条件：**是**。
9. 是否建议 C2 整体封板：**建议**；C2-A/B/C/D 均已通过各自独立验收，无 P0/P1，C2 可申请整体封板。本轮不自动进入 C3/C4。

**PASS**
