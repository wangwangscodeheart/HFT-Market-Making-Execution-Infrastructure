# M1D Phase C 架构设计

日期：2026-12-04（Asia/Tokyo）。本文是 Phase C 设计文档，不包含源码修改。Phase B 已通过最终独立验收；V1.1、ADR001–ADR010、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、M1C 均保持不变。

## 1. Phase C 边界

Phase C 只建立真实 Journal 文件持久化、Batch Commit、durable/acknowledged 前缀和独立 Writer 的运行基础设施：

- Windows `CreateFileW` / `WriteFile` / `FlushFileBuffers`；
- 文件头创建与持久化；
- 完整 BatchTrailer 的 written 边界；
- Flush 成功后的 durable 边界；
- owner 可观察的 acknowledged 前缀；
- Writer 状态、失败处理和独立 Writer 上下文。

**不包含**

- Recovery Scanner、尾部修复、RecoveryCertificate（Phase D）；
- CoreLoop / LocalAdapterSession / LocalDispatchGate 接入；
- JournaledDispatchGate 和发送资格（Phase E）；
- WebBridge、M1F、真实 CTP；
- 性能优化。

Phase C 的 writer 和 file 是独立可测试模块；`p03_persistence` 仍不进入真实运行时路径，除非后续阶段另行批准。

## 2. 当前源码事实

- Phase B `JournalWriter` 是顺序 Writer，只有 `JournalSink::write`，没有 sync、durable、ack 或线程。
- `JournalWriterSnapshot` 只有 `produced_sequence`、`written_sequence`、`next_batch`、`last_written`。
- `JournalFormat` 已有文件头 192B、BatchHeader 208B、RecordHeader 32B、BatchTrailer 64B；CRC、golden bytes、limits/identity 已通过 Phase B。
- `JournalWriterConfig` 绑定 `JournalFileHeader`，普通 Writer 从 `(next_batch=1, written=0)` 开始。
- `LocalAdapterSession` 仍使用 `local.adapter.memory` 的 LocalDispatchGate；没有 JournalWriter。
- `CoreLoop::JournalAppend` 仍为 `NotImplemented`；Phase C 不接入 Core。
- `p03_persistence` 只被 `p03_tests` 链接。

## 3. JournalFile

### 3.1 创建与独占

建议 API：

```text
JournalFile::create_new(path, JournalFileHeader, JournalFileOptions)
JournalFile::write_all(span<const byte>)
JournalFile::sync()          // FlushFileBuffers
JournalFile::close()
```

规则：

- `CREATE_NEW`：文件已存在即失败，不覆盖、不追加、不自动轮转。
- 独占写：`dwShareMode=0`，防止两个 writer 同时写同一文件。
- 只允许新建文件；Phase C 不重新打开旧 Journal。已有文件属于 Phase D recovery 输入。
- 文件路径必须位于已存在目录；目录创建/目录持久化不在 Phase C。
- `FILE_FLAG_WRITE_THROUGH` 可作为辅助，但不能替代 `FlushFileBuffers`。
- 文件句柄由 `JournalFile` RAII 持有；Writer 停止/失败后显式 close。

### 3.2 文件身份

- `JournalId`、`createdWriterEpoch`、limits 写入 FileHeader；
- 创建时 `createdWriterEpoch == writer epoch`；
- Writer 的 `JournalIdentity.journal` 必须等于 FileHeader journal；
- 每个 BatchHeader 的 journalId/writerEpoch 必须与 Writer/File 一致；
- 身份不匹配：fail-closed，不继续写；
- Phase C 不提供“猜测已有文件身份”的路径。

### 3.3 文件头

- 采用 Phase B 的 192B 编码；
- 创建后完整写入 header，再 `FlushFileBuffers`；
- 只有 header sync 成功，才允许第一个 batch；
- header 部分写入、短写、同步失败：Poisoned，不写 batch；
- 不截断、不修复半文件；保留给 Phase D。

## 4. Batch Commit 状态

严格区分：

| 状态 | 定义 | 推进条件 |
|---|---|---|
| produced | batch 已被 Writer 队列接受，boundary 已分配 | queue 有空位且 batch 校验/编码准备成功 |
| written | batch header + records + trailer 全部写入文件 | `write_all` 完整接受所有字节（包括 trailer） |
| durable | 该 batch 及之前连续前缀已通过 `FlushFileBuffers` | sync 成功；durable 前缀连续 |
| acknowledged | owner 已观察并接受某个 durable boundary | 显式 `acknowledge(boundary)`，身份/epoch/batch/seq 匹配 |

不变量：

```text
acknowledged <= durable <= written <= produced
```

- `written` 不等于 durable；没有 sync 不得推进 durable。
- `acknowledged` 不能越过 durable。
- 完整 trailer 是 written batch 的必要条件；无 trailer 的字节不构成提交。
- 失败后不继续产生 batch；已写入的部分数据不能假装回滚。
- ACK 丢失不重写文件；durable 保留，owner 可查询；ack 只影响发送资格（Phase E）。
- 旧 epoch 的 ACK 无效；未来/未知 boundary ACK 无效。

### 4.1 Writer API 语义

Phase C 建议：

```text
JournalProduceResult produce(JournalBatch);  // 排入 bounded queue，返回 produced boundary
JournalDurableSnapshot poll_durable();       // 最新 writer/epoch/durable boundary
Error acknowledge(JournalDurabilityAcknowledgement);
JournalStopResult stop();                    // drain/sync/join
```

`produce` 不承诺 written/durable；`written`/`durable` 由 Writer 线程推进；`acknowledge` 是 owner 显式观测，不由写入函数自动完成。

### 4.2 失败分类

- `FileCreateFailed`
- `FileHeaderWriteFailed`
- `FileHeaderSyncFailed`
- `WriteFailed`
- `ZeroProgress`
- `SyncFailed`
- `SequenceMismatch`
- `WrongWriter`
- `QueueFull`
- `Stopped`
- `Poisoned`
- `CounterExhausted`

失败进入 Poisoned 后：

- 关闭输入队列；
- 不继续 write/sync；
- durable 前缀冻结；
- 已写入的 partial tail 原样保留；
- stop 仍负责 drain 已接受 batch、close handle、join；
- 不自动 reopen，不自动 truncate。

## 5. Writer 线程与队列

### 5.1 必要性

V1.1 要求核心线程不执行 fsync。Phase C 应实现：

- 一个 writer 线程；
- 一个 bounded produce queue；
- owner 侧 produce/poll/ack/stop；
- Writer 线程负责 encode/write/sync；
- WorkSignal/条件变量用于 stop/wake。

不使用无界队列；队列满时 `produce` 返回 `QueueFull`，不分配新的 journal sequence，不伪造 produced batch。调用方（后续 Phase E）必须视为不可发送并保持故障安全。

### 5.2 生命周期

- `start` 必须在 file header durable 之后；
- `produce` 只能由 owner 线程调用；
- writer 线程顺序消费，禁止并发写；
- `stop`：关闭 produce 队列 → drain 已接受 batch → final sync → close file → join；
- writer 异常：记录 `exception_ptr`，Poisoned，关闭队列，stop 时重抛；未观察的析构失败 fail-stop（沿用 M1C 生命周期原则）；
- 文件句柄在 writer 线程退出并 close 后才允许删除/移动；
- 不在析构中吞掉 writer I/O 异常。

### 5.3 ACK 丢失

Writer 只保留 durable 前缀；ACK 是 owner 的观察。ACK 丢失不需要重写：

- `poll_durable` 返回最新累计 durable；
- `acknowledge` 只接受当前 writer/epoch、已知 batch、durable boundary；
- 重复 ACK 幂等；
- 旧/未来 ACK 返回错误；
- Phase C 不实现 dispatch gate 的 ACK timeout；该策略在 Phase E 的 gate 内实现，Phase C 只提供可查询 durable/ack 状态。

## 6. written / durable / acknowledged / recovered

- **written**：完整 batch 字节写入文件句柄；不代表已持久化。
- **durable**：`FlushFileBuffers` 成功的连续 batch 前缀。
- **acknowledged**：owner 明确接受一个 durable boundary；不等于 recovered。
- **recovered**：Phase D 扫描文件后得到的有效前缀；Phase C 不产生 recovered，也不授权发送。

`recoveredSeq` 即使由 Phase D 得到，也不能自动恢复 ACK 或发送资格。

## 7. 故障矩阵

| 场景 | Phase C 行为 | Phase D 继续处理 |
|---|---|---|
| 文件创建失败 | 返回错误；无 writer | 无 |
| FileHeader 部分写入 | Poisoned；无 batch | 扫描/尾部处理 |
| FileHeader sync 失败 | Poisoned；无 durable header | 扫描/尾部处理 |
| Record 部分写入 | Poisoned；written 不推进 | 尾部识别 |
| Trailer 部分写入 | Poisoned；written 不推进 | 未提交尾部 |
| trailer 完整、sync 失败 | Poisoned；written 但不 durable | 可能看到完整 batch |
| sync 成功、ACK 丢失 | durable 保留；ack 滞后 | 不重发 |
| 进程在 header/batch 前中后崩溃 | 文件保留；不自动恢复 | 前缀扫描 |
| 文件尾截断 | 不修复 | truncate 到有效前缀 |
| 中段 CRC/身份损坏 | 不修复 | Failed/证据 |
| 文件身份不匹配 | 创建新文件失败；不覆盖 | 扫描后拒绝 |
| 队列满 | produce QueueFull；无 sequence | 无 |
| Writer 线程异常 | Poisoned；stop 重抛 | 无自动恢复 |

## 8. Phase C 与 Phase D 边界

Phase C 可以：

- 写入完整/部分文件；
- 在进程/失败后保留原始 file；
- 通过解码已写 batch 验证 written/durable 证据；
- 通过 child process 在指定阶段退出，保留原始尾部。

Phase C 不可以：

- 扫描已有文件并选择有效前缀；
- 截断坏尾；
- 生成 RecoveryCertificate/IngressFence；
- 自动 reopen 或恢复发送；
- 将 recoveredSeq 当作 ACK。

## 9. 遗留 P2 处理建议

| P2 | 处理 |
|---|---|
| FileHeader journalId padding 未校验 | **C0 修复**；文件头 canonicality 直接影响文件身份 |
| JournalWriterTestPeer 隔离 | **C0 处理**：改为独立 test build/编译隔离；当前 private friend 不是 public API，但不应成为生产头文件的长期 seam |
| 确定性 OOM 注入 | 可留到 C/D；Phase C 记录为未验证限制，不伪称覆盖 |
| bad_length 测试断言不精确 | **C0 修复**，用重算 header CRC 的 fixture 精确命中 InvalidLength |
| 旧 80B fixture 不完整 | **C0 补完整旧格式 fixture** |
| encode_journal_file_header 错误返回空 vector | 可在 C1 文件头接口中改为明确 result；若接口扩大过大，记录为后续 P3 |

C0 不引入文件 I/O，只收紧 Phase B 格式/测试，是进入文件实现前的最小条件。

## 10. 风险与未解决问题

1. `FlushFileBuffers` 成功不等于真实掉电保证；目录创建/文件发布语义在 Windows 未验证。
2. Phase C 不实现 Recovery Scanner；进程崩溃测试只能检查原始文件/句柄行为，不能宣称完整恢复。
3. Writer 线程引入并发；环境无 TSan，必须在可用 Linux/Clang 环境补 TSan，或在报告中明确未验证。
4. QueueFull、ACK 丢失、WriterFailure 的发送资格最终由 Phase E gate 执行；Phase C 只提供状态，不授权发送。
5. 完整 BusinessEvent/Decision/Intent codec 仍不在 Phase C 范围；Phase C 以已定义的合成/事务记录进行文件与 commit 验证。
6. Windows 目录/rename/链接/权限和共享模式需要真实文件测试；fake sink 不能替代。
7. Phase C 不允许 reopen existing journal；如果真实运行需要跨进程续写，必须由 Phase D/后续 ADR 决定。

## 11. ADR 结论

现有 V1.1 与 ADR006 已覆盖 persistence prefix、writer epoch 和 durable/ack 语义；Phase C 的文件创建/独占/header/trailer 设计是其实现细节，不改变已批准架构。**本轮不建议修改 ADR001–ADR010；如需新增 ADR，应由审查方另行批准。**

## 12. 结论

Phase C 的准确边界是：**真实文件 + header durability + batch trailer written + FlushFileBuffers durable + explicit acknowledged + writer lifecycle**。Recovery、发送资格、Core 接入、WebBridge 和 CTP 全部留在后续阶段。

推荐先完成 C0 的 P2 收口，再按文件 → commit → Writer 线程 → 故障/证据的顺序实施。
