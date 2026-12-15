# M1D Phase C C0 Report

日期：2026-12-04（Asia/Tokyo）。C0 只关闭 Phase B 遗留 P2，不实现 JournalFile、WriteFile、FlushFileBuffers、durable/ACK、Writer 线程或 M1E/M1F。

## 1. 基线

- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- M1C/Phase B 未提交成果完整
- V1.1、ADR001–ADR010、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 未修改
- 未提交、未 push

## 2. C0-01 FileHeader journalId padding

### 修复前

`decode_journal_file_header` 只检查 journalId 有效字节，不检查其后的 padding。构造 journalId 长度后一位非零、CRC 正确的 Header 会被接受。

红灯：

```text
FAIL JOURNAL_FORMAT_file_header_journal_id_padding_must_be_zero
RESULT cases=1 failed=1 assertions=1
```

### 修复

- FileHeader journalId 有效长度后的 padding 必须全零；
- 非零 padding 返回 `UnsupportedFlags`；
- 合法 Header 的编码结果不变（仍为零 padding）。

### 测试

- `JOURNAL_FORMAT_file_header_journal_id_padding_must_be_zero`：修改 padding 后重算 Header CRC，仍必须拒绝。

## 3. C0-02 JournalWriterTestPeer 隔离

### 修复前

`JournalWriter` header 中有无条件 private friend `JournalWriterTestPeer`；外部 TU 可以定义同名 struct 并触达 private 状态。

### 修复

- friend 声明置于 `#ifdef P03_TESTING`；
- 新增 `p03_persistence_test` test-only static library，使用同一 source 并定义 `P03_TESTING`；
- `p03_tests` 链接 `p03_persistence_test`，并定义 `P03_TESTING`；
- 生产 `p03_persistence` 不定义 `P03_TESTING`，Header 不包含 friend；
- 最大 batch/sequence 边界测试仍通过 private test peer，保持真实性；
- 没有新增公共恢复 API，没有 RecoveryCertificate。

### 证据

生产编译 probe（不定义 `P03_TESTING`）尝试访问 private `next_batch_`：

```text
error C2248: cannot access private member
exit=2
```

日志：`peer-negative-compile.log`。

## 4. C0-03 bad_length 精确断言

### 修复前

`JOURNAL_FORMAT_decode_rejects_truncation_crc_and_length_corruption` 只断言 `error != None`；修改 payload length 还会破坏 header CRC，无法证明命中长度分支。

### 修复

- 使用单 record batch；
- 将 record payloadLen 改为小于 recordsBytes；
- 重新计算 record payload CRC 和 record header CRC；
- 解码在 record-area 一致性检查直接返回 `InvalidLength`；
- 断言具体 `JournalFormatError::InvalidLength`。

## 5. C0-04 旧 80B 完整 fixture

### 修复前

旧格式 fixture 只有 80B header + zero tail，不能代表完整旧 batch。

### 修复

- 构造完整的 80B old header + one record header/payload + BatchTrailer；
- 使用固定字段、CRC 和 offsets；
- 208B 解码器在 headerSize 检查返回 `InvalidLength`；
- 不静默转换、不猜测、不兼容旧 header。

## 6. 源码差异

| 文件 | 变化 |
|---|---|
| `src/journal_format.cpp` | FileHeader journalId padding 校验 |
| `include/p03/journal_writer.hpp` | friend 仅在 `P03_TESTING` 下声明 |
| `project03/CMakeLists.txt` | 新增 `p03_persistence_test` test-only library；p03_tests 链接并定义 P03_TESTING |
| `tests/journal_format_tests.cpp` | padding、精确 bad_length、完整旧 80B fixture |
| `tests/journal_writer_tests.cpp` | 保持 private peer 边界测试 |
| `docs/M1D_PHASE_C_C0_REPORT.md` | 本报告 |

未修改任何需要 Phase C1+ 的文件；未新增真实文件 I/O。

## 7. 验证

| 验证 | 结果 |
|---|---|
| Debug CTest | **402/402**；p03_tests 401/0/94,337 |
| Release CTest | **402/402**；p03_tests 401/0/94,337 |
| MSVC ASan CTest | **402/402**；p03_tests 401/0/94,337；stderr 空 |
| Worker death test | 通过 |
| Adapter Ingress tests | 通过 |
| C0 特定测试 | 通过 |
| 残留 worker/helper 进程 | 0 |

## 8. 遗留问题

本轮明确不实现/不覆盖：

1. 确定性 OOM 注入；allocation failure 仍由 Phase B catch 保证，未新增 OOM 测试。
2. `encode_journal_file_header` 对非法输入仍返回空 vector，没有独立错误结果；建议 C1 文件头接口时评估。
3. 没有 JournalFile、WriteFile、FlushFileBuffers、durable/ACK、Writer 线程。
4. 没有 TSan；C0 无线程，环境仍无 TSan 工具链。
5. Phase C1+ 仍未获实施授权。

## 9. Git 与证据

- 未 commit、未 push
- 证据：`project03/evidence-local/2026-12-04-m1d-c0/`
  - Debug/Release/ASan 日志
  - `pre-fix-c0.txt`
  - `peer-negative-compile.log`
  - `tsan-availability.txt`
  - `git-status.txt`、`tracked-diff.patch`
  - `checksums.sha256`

C0 完成，暂停等待审查。只有 C0 独立通过后，才申请 C1 真实文件 I/O 实施授权。
