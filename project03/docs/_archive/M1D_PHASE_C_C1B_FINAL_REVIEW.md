# M1D Phase C C1-B Final Independent Review

日期：2026-12-05（Asia/Tokyo）。本轮只做独立验收；未修改源码、测试、CMake、既有证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- 工作树：C1-B 源码/测试/CMake 未提交；`.idea/`、C0 审查、C1-A 设计未跟踪。
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- V1.1/ADR 无 tracked diff；CoreLoop、OMS、RiskEngine、FundsLedger、LocalDispatchGate 无 diff。
- `project03/docs/M1D_PHASE_C_C1B_REPORT.md` **不存在**（见 P3-1）。

## 2. 源码审查

### 2.1 Windows 创建与独占

**通过。**

- `project03/src/journal_file_win.cpp:31-32` 使用 `CreateFileW`、`GENERIC_WRITE`、`dwShareMode=0`、`CREATE_NEW`、`FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH`。
- 不存在 `OPEN_EXISTING`、`TRUNCATE`、`OPEN_ALWAYS` 或 append 路径。
- 已存在文件映射为 `FileAlreadyExists`；共享冲突映射为 `ExclusiveOpenFailed`；路径/权限错误有明确分类。
- 创建前先校验 Header（`:143-146`），非法 Header 不会先创建文件。
- Header 由唯一正式编码器 `encode_journal_file_header` 生成（`:147-154`），未引入第二套编码逻辑。

### 2.2 Header 写入与 Flush

**正常路径通过；异常路径存在一个 P1。**

- `write_bytes` 循环处理短写、零进展、失败和越界回报（`:118-141`）。
- 零进展有界；写失败 fail-closed；越界 `written` 返回 `InternalFailure`。
- 完整写入后进入 `HeaderWritten`，Flush 成功后才进入 `HeaderSynced`，最终才 `Ready`（`:172-186`）。
- Flush 失败返回 `SyncFailed`，状态 `Failed`，不会进入 Ready。
- `bytes_written` 与 192B Header 长度均被检查。

### 2.3 HANDLE 生命周期

**存在 P1。**

- 正常路径、写失败路径、Flush 失败路径均由 `JournalFile` 析构/显式 `close()` 释放句柄。
- `close()` 失败返回 `CloseFailed`，第二次 `close()` 不重复调用（`:203-227`）。
- `GetProcessHandleCount` 正常路径测试通过。
- **P1-1**：`CreateFileW` 成功后，`new JournalFile(...)` 若抛 `std::bad_alloc`，`created.handle` 没有 RAII 所有者，既泄漏句柄又让 `create_new` 抛出而非返回错误结果（`:171`）。触发条件是创建成功后发生分配失败。影响是文件句柄泄漏、残留文件被锁到进程退出。最小修复：在 `CreateFileW` 前构造 `JournalFile` 对象，或对 `new` 加 `try/catch` 并在 `bad_alloc` 时关闭 `created.handle`。

### 2.4 失败状态与残留

**主要行为通过；真实残留证据不足。**

- 写失败、零进展、Flush 失败、非法 Header、已存在文件均不会进入 Ready。
- fake I/O 的 100B 部分写入后失败测试确认对象不清理残留字节（`tests/journal_file_tests.cpp:205-212`）。
- 生产代码没有删除、截断、reopen 或修复旧 Journal 的路径。
- P2：当前“残留文件”证据是 fake 内存缓冲，不是真实磁盘上的 partial Header；真实部分写入残留属于 C1-C 待验证项，不能由 C1-B 宣称已覆盖。

## 3. 故障注入与测试真实性

- `JournalFileIo` 只覆盖 create/write/flush/close，未引入通用虚拟文件系统，规模合理。
- 生产默认使用 `Win32JournalFileIo`；测试通过 `JournalFileOptions::io` 注入 fake。
- 短写、零进展、写失败、Flush 失败、Close false、越界回报都有确定性测试。

**P2-1：独占测试存在假阳性风险。** `JOURNAL_FILE_exclusive_handle_blocks_second_open`（`tests/journal_file_tests.cpp:132-143`）第二次仍调用 `JournalFile::create_new`，即 `CREATE_NEW`；即使 `dwShareMode` 不是 0，已存在文件也会返回 `ERROR_FILE_EXISTS`。该测试不能证明独占共享模式。最小修复：第一个句柄存活时，用 `CreateFileW(..., OPEN_EXISTING, ...)` 从测试侧尝试第二次打开，断言 `ERROR_SHARING_VIOLATION`。

**P2-2：异常 seam 测试不全。** `write_bytes` 捕获 `io_->write` 异常（`:125-127`）、`create_new` 捕获 create/flush 异常（`:164-166`、`:178-180`）、`close` 捕获 close 异常（`:210-215`），但 fake 测试只覆盖返回 false，没有覆盖 throw。最小修复：增加 create/write/flush/close 抛异常的确定性 fake 测试。

**P2-3：`close()` 抛异常路径可能重复关闭。** `:210-215` 捕获异常后保留 `handle_`，析构 `:78-83` 会再次调用 `io_->close`。若 close 已实际关闭后抛异常，可能 double-close。最小修复：catch 路径将 `handle_` 置空并按 `CloseFailed` 处理，或明确 seam 契约禁止 close 抛异常并有测试保证。

**P2-4：生产头文件暴露注入 seam。** `project03/include/p03/journal_file.hpp:40-43` 的 `JournalFileOptions::io` 在公共 API 中可设置。默认 null，不会隐式注入；但生产调用方仍可显式绕过真实 Win32 I/O。C1-B 可接受，建议 C1-C 前明确 seam 仅测试使用，或改为受控测试构造入口。

## 4. 验证矩阵

| 验证 | 结果 |
|---|---|
| Debug 全量 CTest | **418/418**；p03_tests 417 cases / 0 failed / 94,430 assertions |
| Release 全量 CTest | **418/418**；同 aggregate |
| MSVC ASan 全量 CTest | **418/418**；30.18s；stderr 0 字节；无 ASan marker |
| C1-B 专项 | 16/16 |
| M1C Worker death test | 1/1 |
| Adapter Ingress | 20/20 |
| Phase B/C0 | 32/32 |
| V1.1/ADR | 无 diff；V1.1 hash 匹配 |
| 架构边界 | Core/LocalDispatchGate/OMS/Risk/Funds 无 diff；JournalFile 未接入运行时 |

证据：

- `project03/evidence-local/2026-12-05-m1d-c1b-accept-debug-01/`
- `project03/evidence-local/2026-12-05-m1d-c1b-accept-release-01/`
- `project03/evidence-local/2026-12-05-m1d-c1b-accept-asan-01/`
- ASan 使用当前进程临时 PATH，加载 `clang_rt.asan_dynamic-x86_64.dll`、Debug CRT 和 UCRT；未永久修改系统 PATH。

TSan 未执行；ASan 不能替代 TSan，C1-B 无线程，但仍不宣称并发验证。

## 5. 其他发现

- **P3-1**：C1-B 实施报告 `project03/docs/M1D_PHASE_C_C1B_REPORT.md` 缺失。C1-B 任务要求该报告及证据清单；当前只能依据源码、测试和验收日志审查。
- **P3-2**：C1-A 设计的 `std::unique_ptr` 注入改为 `std::shared_ptr`，`JournalFileIo::create_new` 返回 `JournalIoCreate` 而非 `JournalFileCreateResult`；实现上更清晰，但应在 C1-B 报告中记录该最小偏离。
- **P3-3**：`project03/docs/M1D_PHASE_C_ARCHITECTURE.md:34` 仍写 `p03_persistence` 只被 `p03_tests` 链接；C0 后实际使用 `p03_persistence_test`，建议文档同步。
- **P3-4**：`Created`、`HeaderWritten`、`HeaderSynced` 只存在于内部状态，现有测试只能观察最终 `Ready/Failed`；状态机源码正确，但中间状态没有可观察测试。

## 6. 结论

1. C1-B 是否满足 C1-A 设计：**基本满足**；存在 P1 异常安全缺陷和若干测试/文档缺口。
2. `CREATE_NEW` 与独占语义：**源码正确**；测试未真正证明 `dwShareMode=0`。
3. Header 完整写入及 Flush 边界：**正常与注入失败路径可信**；不等于掉电持久化。
4. 初始化失败是否必然不进入 Ready：**是**；失败路径均 fail-closed。
5. HANDLE 泄漏或错误所有权：正常路径无泄漏；`new JournalFile` 分配失败路径存在 **P1-1**。
6. 注入测试是否可信：短写/零进展/失败/Flush 失败可信；独占、close/write/flush 抛异常和真实 partial 残留不足。
7. P0/P1：无 P0；存在 **P1-1**。
8. 是否正式验收 C1-B：**CONDITIONAL PASS**；修复 P1-1（并建议补 P2-1/P2-2）后可无条件验收。
9. 是否建议批准 C1-C：**暂不建议**，先关闭 P1-1；C1-B 报告补齐后再申请 C1-C。

**CONDITIONAL PASS**
