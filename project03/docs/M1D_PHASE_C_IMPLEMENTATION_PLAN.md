# M1D Phase C 实施计划

日期：2026-12-04（Asia/Tokyo）。本文件是实施计划，不修改源码、测试或 CMake。Phase C 不进入 Core、LocalDispatchGate、Recovery Scanner 或发送资格。

## 1. 总体顺序

```text
C0 P2/测试收口
→ C1 JournalFile 创建、文件头、独占与 FlushFileBuffers
→ C2 durable commit / acknowledged 前缀 / 失败状态
→ C3 独立 Writer 线程与 bounded queue
→ C4 真实文件故障、进程退出证据与 Phase C 验收
```

每个批次独立审查、独立验收；C1 失败不启用 C2/C3 的 Writer，C2 失败不启用 C3 并发，C3 失败不进入 C4 整体验收。

## 2. C0：Phase B P2 收口

**目标**

在引入文件 I/O 前关闭格式/测试的已知 P2，保持纯格式层。

**文件范围**

- `tests/journal_format_tests.cpp`
- `tests/journal_writer_tests.cpp`
- 必要时 `include/p03/journal_writer.hpp` 的 private test seam 隔离
- `docs/M1D_JOURNAL_FORMAT.md`

**设计契约**

- FileHeader journalId padding 必须为零；
- bad_length 测试通过重算 header CRC 精确命中 `InvalidLength`；
- 旧 80B 使用完整固定 fixture；
- test peer 不进入生产公共 API；
- 不改变 Phase B 已通过的写语义。

**正常路径**

- Phase B 400 unit / 401 CTest 继续通过；
- 新增 padding/old fixture/precise error 测试通过。

**故障路径**

- 非零 FileHeader padding → `UnsupportedFlags`；
- 旧 80B → `InvalidLength`；
- precise bad length → `InvalidLength`；
- test peer 仅测试编译可见。

**验收**

- 不改变既有合法文件/批次字节；
- 所有 Phase B 测试通过；
- 格式文档与测试一致。

**回滚边界**

C0 只涉及测试/极小格式校验；若失败，回退 C0，不影响已通过的 Phase B 主实现。

## 3. C1：JournalFile

**目标**

实现真实 Windows 文件创建、文件头写入、独占写和 `FlushFileBuffers`，但不做 Writer 线程、ACK 或 Recovery。

**文件范围**

- 新增 `include/p03/journal_file.hpp`
- 新增 `src/journal_file_win.cpp`
- 新增 `tests/journal_file_tests.cpp`
- CMake：`p03_persistence` 加入文件实现/测试（实施时）

**设计契约**

- `CREATE_NEW`，拒绝已有文件；不覆盖、不追加；
- `dwShareMode=0` 独占写；
- 文件所在目录必须已存在；
- 写 192B FileHeader，完整写入后 `FlushFileBuffers`；
- header sync 成功前不允许 batch；
- 错误返回明确 `JournalFileError`；不静默；
- RAII close；不抛出失败 close；
- Phase C 不 reopen 已有 Journal。

**正常路径**

- 新文件创建成功；
- header 字节与 Phase B golden 一致；
- header flush 成功；
- batch 字节可完整写入；
- close 后文件可读，header/batch 可解码。

**故障路径**

- 文件已存在 → create failed；
- 目录不存在/权限拒绝 → create failed；
- header 短写/零进展 → failed；
- `FlushFileBuffers` 失败 → failed；
- 错误句柄不得被再次使用；
- partial file 保留，不修复。

**测试矩阵**

- 新文件正常创建/关闭；
- 已存在文件拒绝；
- 只读目录/不存在目录；
- header byte equality/golden；
- header 短写 fake file + 真实文件正常 sync；
- 4096/1MiB/16MiB 边界与失败；
- 文件句柄泄漏/flush/close 重复调用。

**验收**

- 真实文件 header 可独立解码；
- 失败不会留下可误认为完整 header 的状态；
- 所有错误有分类，未捕获异常不产生“成功”；
- 不实现 Recovery 或自动 truncate。

**回滚边界**

C1 仅新增独立 JournalFile；失败时删除 C1 target/测试，不改变 Phase B Writer。

## 4. C2：Durable Commit 与 ACK

**目标**

把 Phase B 的 written 语义扩展为 `durable` 与 `acknowledged`，并固化失败状态。

**文件范围**

- `include/p03/journal_writer.hpp`
- `src/journal_writer.cpp`
- `include/p03/journal_sink.hpp`（或扩展 `JournalSink::sync`）
- `tests/journal_writer_tests.cpp`
- 新增 `tests/journal_commit_tests.cpp`（如需独立）
- `docs/M1D_JOURNAL_FORMAT.md`/Phase C 文档更新

**设计契约**

```text
produced <= written <= durable
acknowledged <= durable
```

- produce 只表示批已被队列接受并分配边界；
- written 只在完整 header+records+trailer 写完后推进；
- durable 只在 `FlushFileBuffers` 成功后推进；
- acknowledge 只接受当前 writer/epoch/durable boundary；
- ACK 丢失不重写；重复 ACK 幂等；
- 旧/未来 ACK 拒绝；
- sync/write/identity/sequence 失败 → Poisoned，后续 produce 拒绝；
- partial sink 字节不回滚，Phase D 负责尾部。

**正常路径**

- header 已 durable；
- 单 batch 写入 → written → sync → durable → owner acknowledge；
- 多 batch 连续；
- durable/ack snapshot 正确；
- 关闭前 final sync。

**故障路径**

- 短写/零进展/写入错误；
- trailer 前失败；
- 完整写入但 sync 失败；
- sync 成功但 ack 丢失；
- 旧 epoch/错 batch/未来 boundary ACK；
- queue/sequence 失败；
- Poisoned 后 produce/ack 行为。

**测试矩阵**

- fake sink 的 write/sync 脚本；
- 真实文件成功 sync；
- 失败后 written/durable 前缀不推进；
- ack 丢失、重复、旧 epoch、未来 boundary；
- 4096/1MiB/16MiB；
- 计数饱和/耗尽。

**验收**

- 不出现 `acknowledged > durable`；
- 不出现 `written=true` 而 trailer 不完整；
- sync 失败绝不推进 durable；
- ACK 丢失不触发重写或自动 reopen；
- 失败后不继续产生新批次。

**回滚边界**

可移除 sync/durable/ack 扩展并保留 Phase B Writer；不得回退已通过的文件/格式证据。

## 5. C3：独立 Writer 线程与 bounded queue

**目标**

在 C2 的 durable 引擎上建立 owner 与 writer 的边界，避免 Core/owner 执行 fsync。

**文件范围**

- `include/p03/journal_writer.hpp`
- `src/journal_writer.cpp`
- 复用 `BoundedQueue`/`WorkSignal`，不新造队列
- `tests/journal_writer_tests.cpp`
- `tests/journal_thread_tests.cpp`（或等价）

**设计契约**

- owner produce / poll / acknowledge / stop；
- writer 线程唯一写文件；
- bounded queue；满时 produce 返回 QueueFull，不分配 sequence，不伪造 produced；
- stop 关闭输入 → drain 已接受 batch → final sync → close → join；
- writer 异常保存 exception_ptr，Poisoned，stop 重抛；
- 未观察异常析构 fail-stop；
- 不阻塞 owner 等 fsync。

**正常路径**

- 单/多 batch 并发 produce 与 writer 消费；
- queue full/empty；
- stop 在空闲/处理中/队列有数据时都退出；
- ack poll/ack 与写入交错；
- 文件句柄关闭后无泄漏。

**故障路径**

- queue full；
- writer 线程写失败/sync 失败；
- stop 与 produce 交错；
- 重复 stop；
- 析构未观察异常；
- 线程关闭期间无死锁/悬挂。

**验收**

- 无死锁、丢失唤醒、悬挂线程、重复消费；
- 失败后无新写入；
- queue full 没有 sequence gap；
- stop/join 可重复安全；
- TSan 条件允许时执行；否则记录限制。

**回滚边界**

线程层失败可回退到 C2 顺序 durable writer；C2 文件和 commit 证据保留。

## 6. C4：故障证据与 Phase C 验收

**目标**

验证真实文件、短写/同步失败、进程退出和文件身份，不实现 Phase D recovery。

**测试**

- 新文件 header durable；
- batch 完整/无 trailer/partial trailer；
- write 短写/零进展；
- sync 失败；
- child process 在 header 后、batch trailer 前、trailer 后、sync 后退出；
- 原始文件保留；
- 文件已存在、错误身份、旧 epoch；
- 中段 CRC/尾部截断只作为 Phase D 输入，不在 C 修复；
- 真实 FlushFileBuffers 成功路径；
- 无残留 writer/file handle。

**验收**

- 所有失败分类和文件字节可审计；
- written/durable/ack 不混淆；
- 不产生 RecoveryCertificate；
- 不自动 reopen/truncate/发送；
- Debug/Release/ASan 通过；
- 证据 checksums。

**回滚边界**

C4 只增加测试/证据，不改业务实现；失败可保留文件证据并回退到 C3。

## 7. 文件级变更清单

| 文件 | 阶段 |
|---|---|
| `include/p03/journal_file.hpp` | C1 |
| `src/journal_file_win.cpp` | C1 |
| `include/p03/journal_writer.hpp` | C2/C3 |
| `src/journal_writer.cpp` | C2/C3 |
| `tests/journal_file_tests.cpp` | C1 |
| `tests/journal_commit_tests.cpp` | C2 |
| `tests/journal_thread_tests.cpp` | C3 |
| `tests/journal_format_tests.cpp` | C0 |
| `tests/journal_writer_tests.cpp` | C0/C2 |
| `CMakeLists.txt` | C1/C3 |
| `docs/M1D_PHASE_C_ARCHITECTURE.md` | 设计 |
| `docs/M1D_PHASE_C_IMPLEMENTATION_PLAN.md` | 设计 |

## 8. 最终 Phase C 验收矩阵

| 项目 | 验收 |
|---|---|
| 新文件/独占 | 创建成功；已存在拒绝；无共享 writer |
| Header | 完整写入 + flush；失败不可产生 batch |
| Written | trailer 完整才推进 |
| Durable | 仅 sync 成功推进 |
| ACK | 仅 leader/durable boundary；旧/未来拒绝 |
| 失败 | Poisoned；不继续写；partial tail 保留 |
| 队列 | bounded；满返回 QueueFull；无 sequence gap |
| 生命周期 | stop/drain/final sync/close/join |
| 证据 | 真实文件 + child process + checksums |
| 不在范围 | Recovery/truncate/certificate/gate/CTP/WebBridge |

## 9. 风险与回滚

- Windows 文件系统/目录同步语义不完整；真实掉电不可由 C 证明。
- Writer 线程需 TSan 或明确未验证；不得以 ASan 替代。
- 所有真实文件测试必须在独立临时目录，失败保留原始文件证据。
- 每个批次保留上一阶段可运行基线；不得覆盖 M1C/Phase B 证据。
- 未获批准前不接入 CoreLoop、LocalDispatchGate、LocalAdapterSession 或发送资格。
