# M1D Phase B Repair and Acceptance Report

> Conditional P1 修复见 `M1D_PHASE_B_CONDITIONAL_FIX_REPORT.md`；当前最终结果为 401/401 CTest、400 unit、94,336 assertions。

日期：2026-12-04（Asia/Tokyo）。范围：修复 M1D Phase B 的 H1/H2 及审查发现的边界与验证缺口；未进入真实文件、durable ACK、Writer 线程、JournaledDispatchGate 或 M1F 恢复。

## 1. 基线

- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- M1C 未提交成果保持完整
- V1.1、ADR001–ADR010、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 未修改
- 未提交、未 push

## 2. 修复内容

### H1 Sink 异常 fail-closed

- sink 抛异常 → `JournalAppendError::SinkException`，Writer `Poisoned`，记录 fault，`written_sequence` 不推进，后续 append 拒绝；
- `encode_journal_batch` 的 `std::bad_alloc` → `AllocationFailure`；
- 其他编码异常 → `InternalFailure`；
- `produced_sequence` 可在写出前推进，`written_sequence` 只在完整字节写完后推进；
- 部分 sink 已接收字节不回滚；Phase C 必须结合文件尾恢复处理。

### H2 FileHeader limits 一致

- `JournalLimits` 类型；
- validate/encode/decode 绑定 `JournalFileHeader`；
- `journal_limits(header)` 将 Header 声明转为有效 limits；
- WriterConfig 绑定 Header，不能独立放宽；
- 覆盖“Header 声明小于 payload/batch”、精确最大值、超过一个单位。

### 格式身份

- `BatchHeader` 从 80B 扩展为 **208B**，加入 journalIdLen[68]、journalId[72..199]、crc32[200]；
- decode 校验 BatchHeader journalId 与期望 Header；
- 文件头、BatchHeader、RecordHeader、BatchTrailer 有独立 golden byte fixtures；
- BatchHeader 记录 journalId，旧 80B header 明确拒绝；
- journalId padding 必须为零；
- record/trailer flags/reserved 非零拒绝。

### 其他

- 空 batch decode 返回 `EmptyBatch`；
- `JournalWriterState::Exhausted` / `CounterExhausted`，max batch/sequence 不回绕；
- Writer 构造非法配置拒绝；
- 无公共 recovery priming；普通 Writer 固定从 `(1,0)` 开始；测试使用 private test peer。

## 3. 新增测试

- golden FileHeader/BatchHeader/RecordHeader/Trailer bytes；
- throwing sink；
- prewrite identity/sequence failure sink 为空；
- partial sink failure 保持 `last_written`/`next_batch`；
- Header limits exact/one-short/mismatch；
- 空 batch、wrong journal、flags/reserved、padding、旧 80B；
- unknown record type、schema 0、first+count overflow；
- exact max record count、max batch number；
- Writer max batch/sequence exhaustion、invalid config；
- 普通 Writer 固定前缀。

Phase B 专项测试 26 项；完整 unit 400 项。

## 4. 验证结果

| 验证 | 结果 |
|---|---|
| Debug CTest | **401/401**；p03_tests 400/0/94,336 |
| Release CTest | **401/401**；p03_tests 400/0/94,336 |
| MSVC ASan CTest | **401/401**；p03_tests 400/0/94,336；stderr 空 |
| M1C Worker death test | 通过 |
| M1C Adapter Ingress tests | 通过 |
| 剩余 worker/helper 进程 | 0 |
| TSan | 未执行，环境无 clang++/g++/clang/clang-cl、WSL 无发行版、无 docker/podman；ASan 不替代 TSan |

## 5. 剩余限制

1. 真实文件、fsync、durable/acknowledged/recovered 前缀仍未实现。
2. Writer 仍为顺序 Writer，无线程/有界队列；TSan 未执行。
3. allocation failure 已 fail-closed，但没有确定性 OOM 注入测试。
4. 部分 sink 写入不可回滚，依赖 Phase C 文件尾恢复。
5. 完整 BusinessEvent/Decision/DispatchIntent codec 尚未实现；Phase B 使用合成 payload。
6. 没有 JournaledDispatchGate、ACK 身份验证和发送资格。

## 6. 证据

- `evidence-local/2026-12-04-m1d-b-conditional2/`
  - Debug/Release `ctest.log`、`tests.log`、run status、toolchain
  - `asan-ctest.stdout`、`asan-info.txt`
  - `tsan-availability.txt`
  - `git-status.txt`、`tracked-diff.patch`
  - `checksums.sha256`

本报告保留 Phase B 修复记录；最终 Conditional 修复见专用报告。未提交、未 push。
