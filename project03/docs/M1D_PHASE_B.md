# M1D Phase B 报告：格式与基础 Writer

> 后续 B1/B2 修复见 `M1D_PHASE_B_REPAIR_REPORT.md`，Conditional P1 修复见 `M1D_PHASE_B_CONDITIONAL_FIX_REPORT.md`；当前最终结果为 401/401 CTest、400 unit、94,336 assertions。本文保留 Phase B 初次实现记录。

日期：2026-12-04（Asia/Tokyo）。本轮只完成阶段 B：wire format、边界测试、失败注入和最小顺序 Writer。未实现真实文件、fsync、durable ACK、Writer 线程或发送资格。

## 1. 源码差异

| 文件 | 变化 |
|---|---|
| `include/p03/journal_format.hpp` | Journal wire format 类型、边界/编解码 API、CRC32 |
| `src/journal_format.cpp` | 显式 little-endian 编解码、CRC、长度/序号/截断校验 |
| `include/p03/journal_writer.hpp` | `JournalSink`、最小顺序 `JournalWriter`、fault/snapshot |
| `src/journal_writer.cpp` | 短写、零进展、IO/契约失败 poison、produced/written 跟踪 |
| `tests/journal_format_tests.cpp` | 格式/边界/CRC/截断测试 |
| `tests/journal_writer_tests.cpp` | 短写/零进展/IO/序号/契约测试 |
| `project03/CMakeLists.txt` | 新增 `p03_persistence` 库并注册测试 |
| `docs/M1D_JOURNAL_FORMAT.md` | Phase B 格式规范 |
| `docs/M1D_PHASE_B.md` | 本报告 |

未修改 CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1、ADR。

## 2. 失败优先

实现前测试真实编译失败，因为 `p03/journal_format.hpp` 和 `p03/journal_writer.hpp` 尚不存在。这是功能缺失红灯，不是伪造的运行时失败。随后实现最小格式和顺序 Writer。

## 3. 已实现语义

- 固定文件头、BatchHeader、RecordHeader、BatchTrailer；
- magic/version/header size/CRC 校验；
- journalId、payload/batch/记录数上限；
- first/last/prev 连续，序号不得 0、空洞、重叠或回绕；
- 截断、CRC、非法长度、未知类型拒绝；
- 顺序 Writer 短写继续、零进展有界、失败 Poisoned；
- produced/written 跟踪，失败不推进 written。

## 4. 明确未实现

- 真实 Windows 文件、`CreateFile`/`WriteFile`/`FlushFileBuffers`；
- durable/acknowledged/recovered 前缀；
- Writer 线程和 bounded queue；
- ACK 身份验证/丢失；
- 进程崩溃恢复；
- JournaledDispatchGate、发送资格；
- 完整 BusinessEvent payload codec。Phase B 使用合成 payload，不宣称完整业务日志。

## 5. 当前验证

最终修复后的验证结果：

| 验证 | 结果 |
|---|---|
| Debug CTest | **401/401**；p03_tests 400/0/94,336 |
| Release CTest | **401/401**；p03_tests 400/0/94,336 |
| MSVC ASan CTest | **401/401**；p03_tests 400/0/94,336；stderr 空 |
| Phase B 专项 | 格式、Writer、golden bytes、limit、异常与边界测试 |

原始证据：

- `evidence-local/2026-12-04-m1d-b-conditional2/`

## 6. 剩余限制

1. Phase B 没有 fsync；`written_sequence` 不是 durable，更不能授权发送。
2. 没有真实文件/进程崩溃证据；短写/EIO/ENOSPC 为 fake sink 注入，不是掉电实验。
3. 完整业务 codec 尚未实现。
4. CRC32 不是密码学认证。
5. 没有 TSan；Phase B Writer 仍是顺序 Writer。

## 7. 暂停

Phase B 已完成后置修复；等待最终独立审查。未提交、未 push；M1C 未提交成果保持完整。
