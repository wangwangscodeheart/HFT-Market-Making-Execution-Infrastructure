# M1D Phase C C1-B R3 Fault Verification Report

日期：2026-12-05（Asia/Tokyo）。本轮只完成 R3；未进入 R4/C1-C，未修改 CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 新增测试

### 1.1 真实 Windows 独占语义

`JOURNAL_FILE_exclusive_share_mode_rejects_open_existing`

- 用 `JournalFile::create_new` 以 `CREATE_NEW` + `dwShareMode=0` 创建并保持句柄打开。
- 测试侧用 `CreateFileW(..., GENERIC_READ, FILE_SHARE_READ|WRITE|DELETE, ..., OPEN_EXISTING, ...)` 第二次打开。
- 第二次打开失败，`GetLastError()==ERROR_SHARING_VIOLATION`。
- 原 `JournalFile` 仍 Ready。
- 原文件长度保持 192B，内容未变。
- 关闭原句柄后，测试侧可重新以 `GENERIC_READ` + `FILE_SHARE_READ` 打开，读回内容与正式 Header 编码一致。

这不是用第二次 `CREATE_NEW` 失败代替独占测试。

### 1.2 Seam 异常

新增 `FaultingRealIo` 测试 seam，使用真实 `CreateFileW`/`WriteFile`/`FlushFileBuffers`/`CloseHandle`，并按阶段注入异常：

- `JOURNAL_FILE_seam_create_throws_before_create`
- `JOURNAL_FILE_seam_create_throws_after_create_closes_handle`
- `JOURNAL_FILE_seam_write_throws_before_write_is_fail_closed`
- `JOURNAL_FILE_seam_write_throws_after_partial_preserves_prefix`
- `JOURNAL_FILE_seam_flush_throws_before_flush_is_fail_closed`
- `JOURNAL_FILE_seam_flush_throws_after_flush_is_fail_closed`

### 1.3 Seam 创建契约

`JournalFileIo::create_new` 的契约已在 `journal_file.hpp` 明确：

```text
Must return an owned handle or throw without leaving a live handle behind.
If creation succeeds and a later step fails, close the handle before throwing.
```

`FaultingRealIo` 的 `throw_after_create` 分支先真实创建文件、关闭句柄，再抛出异常，测试验证：

- `JournalFile::create_new` 返回 `InternalFailure` / stage `Create`。
- 不返回 JournalFile 对象，不进入 Ready。
- 文件作为残留保留，长度 0。
- seam 的关闭次数为 1；测试侧可用共享读/写/删除成功打开，证明无泄露句柄。
- 同路径再次 `CREATE_NEW` 返回 `FileAlreadyExists`。

## 2. Seam 故障结果

| 故障 | 结果 | 文件 | HANDLE/状态 |
|---|---|---|---|
| create 前抛异常 | `InternalFailure` / `Create`，无对象 | 不存在 | 无 handle |
| create 后抛异常 | `InternalFailure` / `Create`，无对象 | 0B 残留 | seam 关闭 1 次 |
| write 前抛异常 | `InternalFailure` / `HeaderWrite`，对象 Failed | 0B 残留 | 后续 flush 未执行；close 1 次 |
| 写入 64B 后抛异常 | `InternalFailure` / `HeaderWrite`，对象 Failed | 64B 残留 | 前 64B 与 Header 编码前缀一致；flush 未执行 |
| flush 前抛异常 | `InternalFailure` / `HeaderSync`，对象 Failed | 192B | 底层 flush 未执行；close 1 次 |
| flush 执行后抛异常 | `InternalFailure` / `HeaderSync`，对象 Failed | 192B | 底层 flush 已执行但不能证明掉电耐久；close 1 次 |

所有失败路径均未进入 Ready，未自动删除/截断/覆盖/修复文件，未继续执行后续阶段。

## 3. Partial Header 残留

`JOURNAL_FILE_seam_write_throws_after_partial_preserves_prefix` 使用真实文件：

- `CreateFileW(CREATE_NEW)` 创建成功。
- `WriteFile` 实际写入 64B Header 前缀。
- seam 在后续写入抛异常。
- 关闭后可独立读回 64B。
- 残留字节等于 `encode_journal_file_header` 的前 64B。
- 同路径再次 `CREATE_NEW` 返回 `FileAlreadyExists`，文件长度仍为 64B。

区分：

- **真实 Windows 字节**：文件创建和 64B 写入由真实 `CreateFileW`/`WriteFile` 完成。
- **注入故障**：后续写入异常由测试 seam 注入。
- **未证明**：进程崩溃、掉电、OS 缓存/磁盘耐久性；`FlushFileBuffers` 执行后抛异常也不代表已持久化。

## 4. 失败状态与所有权

- 所有初始化失败路径状态为 `Failed`，`ready()==false`。
- 未完成 Header 不构成有效 Journal。
- 显式 close 后底层关闭次数为 1，R2 的 `CloseUnknown`/`CloseFailed` 终止语义保持。
- 析构保持 `noexcept`。
- 未观察到 double-close。
- 错误分类区分 `InternalFailure`、`FileAlreadyExists`、`ERROR_SHARING_VIOLATION`。
- 未因错误处理隐式重写文件。

## 5. 验证结果

| 验证 | 结果 |
|---|---|
| Debug 全量 CTest | **430/430** |
| C1-B 专项 | **28/28** |
| MSVC ASan C1-B 专项 | **28/28**；stderr 0 字节；无 ASan 报告 |
| R1 分配失败回归 | 通过 |
| R2 close 异常/重复关闭回归 | 通过 |
| Worker death / Ingress / Phase B/C0 | 包含在全量 CTest 中通过 |

证据：

- `project03/evidence-local/2026-12-05-m1d-c1b-repair-r3/`
- `project03/evidence-local/2026-12-05-m1d-c1b-repair-r3-asan/`

## 6. 遗留风险

1. `JournalFileIo::create_new` 若在创建成功后抛异常，生产代码无法知道已创建的 HANDLE；当前通过 seam 契约要求实现方先关闭再抛。真实 `Win32JournalFileIo` 不抛异常，测试 seam 遵守契约。
2. seam 抛异常前后是否已执行底层操作，调用方无法完全区分；对 close 采用 R2 的 `CloseUnknown` 终止策略。
3. 尚未执行 Release 全量、ASan 全量和最终 C1-B 修复报告；这些属于 R4。
4. 未验证真实掉电、进程崩溃、真实磁盘 I/O 失败；本轮只证明真实 Windows 文件字节与注入故障下的失败封闭性。
5. TSan 未执行；C1-B 无线程。

## 7. Git 状态

- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- C1-B/R1/R2/R3 修改仍未提交。
- 受保护架构文件无 diff。
- 未 commit、push、reset、clean。

## 8. R4 条件

R3 的真实独占、seam 异常、真实 partial 残留均通过；R1/R2 回归通过；未发现新的 P0/P1。具备进入 R4 最终回归的条件，但需用户另行授权。
