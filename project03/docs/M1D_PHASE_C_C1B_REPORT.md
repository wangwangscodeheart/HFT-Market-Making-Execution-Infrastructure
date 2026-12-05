# M1D Phase C C1-B JournalFile Implementation Report

日期：2026-12-05（Asia/Tokyo）。本文件补齐 C1-B 实施记录；详细修复与最终验证见 `M1D_PHASE_C_C1B_REPAIR_FINAL_REPORT.md`、`M1D_PHASE_C_C1B_R3_REPORT.md` 和 C1-B 独立审查报告。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- C1-A 设计：`project03/docs/M1D_PHASE_C_C1A_DESIGN.md`
- 未修改 V1.1、ADR001–ADR010、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger。

## 2. 实施范围

新增：

- `project03/include/p03/journal_file.hpp`
- `project03/src/journal_file_win.cpp`
- `project03/tests/journal_file_tests.cpp`

最小修改：

- `project03/include/p03/journal_format.hpp`：新增 `validate_journal_file_header`。
- `project03/src/journal_format.cpp`：Header 校验复用；既有编码字节不变。
- `project03/CMakeLists.txt`：将 `journal_file_win.cpp` 加入 `p03_persistence` 与 `p03_persistence_test`，将测试加入 `p03_tests`。

## 3. API 与语义

- `JournalFile::create_new`：`CreateFileW` + `GENERIC_WRITE` + `dwShareMode=0` + `CREATE_NEW`，不覆盖、不追加、不 reopen。
- Header 先经过 `validate_journal_file_header` 和唯一正式编码器；192B 完整写入后才 `FlushFileBuffers`。
- 状态：`Created -> HeaderWritten -> HeaderSynced -> Ready`；失败进入 `Failed`。
- `write_all`/`sync` 仅是后续 C2 的字节原语；C1-B 不解析/提交 Batch，不建立 durable/acknowledged/recovered 前缀，也不授权交易发送。
- `JournalFile` 是 HANDLE 的唯一所有者；析构 `noexcept`；正常/失败/异常路径均有明确关闭策略。
- `CloseFailed` 与 `CloseUnknown` 都是终止状态；未知结果不重试原始 HANDLE。

## 4. 测试与验证

- 真实 Windows：创建、Header 读回、golden bytes、已存在拒绝、独占 `ERROR_SHARING_VIOLATION`、非法 Header、目录/路径分类、句柄释放。
- 注入路径：短写、零进展、WriteFile 失败、Flush 失败、越界写入回报、close 失败、close 前/后抛异常、bad_alloc、create 前/后异常、部分写入后异常。
- 真实 partial Header：实际写入 64B 后注入失败，残留 64B 前缀，未 Ready，同路径 CREATE_NEW 拒绝。
- R1 分配失败：HANDLE 由本地守卫关闭，残留文件保留，未 Ready。
- R2 close：`CloseFailed`/`CloseUnknown` 不重复关闭；析构不重试未知 HANDLE。
- R3：真实独占、seam 异常、partial 残留通过。

最终 R4 全量结果与证据见最终报告。

## 5. 未实现/未宣称

- 不实现 Batch Commit、durable/acknowledged、Writer Thread、bounded queue、Recovery、RecoveryCertificate、JournaledDispatchGate。
- 不宣称掉电持久化、崩溃恢复或真实交易发送资格。
- 未执行 TSan；C1-B 无线程。
- `FlushFileBuffers` 成功只表示 OS 报告本次同步成功。

## 6. 结论

C1-B 最小 JournalFile 文件头初始化实现完成，已通过 R1–R4 验证；正式独立验收仍待用户组织。
