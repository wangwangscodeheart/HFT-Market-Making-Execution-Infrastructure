# M1D Phase B Conditional Fix Report

日期：2026-12-04（Asia/Tokyo）。本轮修复独立审查确认的 P1-1、P1-2，并补齐关键 P2 验证。未进入 Phase C；没有真实文件、fsync、durable/ACK、Writer 线程或 JournaledDispatchGate。

## 1. 基线

- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- M1C 未提交成果保持完整
- V1.1、ADR001–ADR010、CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 未修改
- 未提交、未 push

## 2. P1-1 Recovery Priming

### 原问题

`JournalWriterConfig` 公开 `next_batch` / `written_sequence`，普通调用方可构造任意历史前缀；Writer 会接受并产生看似连续的 Snapshot。

### 修复

- 删除 `JournalWriterConfig.next_batch` / `written_sequence`；
- 普通 Writer 固定从 `next_batch=1, written_sequence=0` 开始；
- `JournalWriterConfig` 只保留 writer identity、retry budget、已绑定 `JournalFileHeader`；
- 最大 batch/sequence 测试改用 private `JournalWriterTestPeer`，不是 public 构造入口；
- 没有引入 recovery seed/certificate，也没有提前实现 M1F 恢复。

### 回归

- `JOURNAL_WRITER_ordinary_construction_has_fixed_prefix_and_no_public_priming`：
  - 初始 `next_batch=1`、`written_sequence=0`、`produced_sequence=0`；
  - 使用 `previous_last=5` 的 batch 返回 `SequenceMismatch`，sink 为空，Writer Poisoned；
- 最大 batch/sequence 测试通过 private test peer 注入；
- 不存在普通配置伪造任意前缀的公开路径。

## 3. P1-2 JournalLimits 强制绑定

### 原问题

`decode_journal_batch` 默认使用 `JournalLimits{}`，WriterConfig 也可独立设置 limits，导致 Header 限制可被绕过。

### 修复

- `validate_journal_batch`、`journal_batch_boundary`、`encode_journal_batch`、`decode_journal_batch` 全部接收 `JournalFileHeader`；
- 移除公开的默认 `JournalLimits` 路径；
- Header 是 limits 权威来源；`journal_limits(header)` 仅供内部转换；
- `JournalWriterConfig` 绑定 `JournalFileHeader`，Writer 使用同一 Header limits；
- Writer 构造校验 Header journal identity、非零 created epoch、limits 合法；
- BatchHeader journalId 必须与 Header 一致；
- 非法 Header limits 在编码/解码前拒绝。

### 回归

- Header max record 小于 payload → `PayloadTooLarge`；
- Header max batch 小于 record bytes → `BatchTooLarge`；
- 精确最大值允许、超过一个单位拒绝；
- `JOURNAL_FORMAT_header_limits_are_enforced_by_validate_encode_and_decode` 验证 validate/encode/decode 使用同一 Header；
- `JOURNAL_WRITER_limits_and_invalid_configuration_are_rejected` 验证 Writer 使用 Header limits；
- 不存在默认 `JournalLimits` 绕过路径（API 已移除默认参数）。

## 4. P2 收口

新增验证：

- FileHeader/BatchHeader/RecordHeader/Trailer golden bytes；
- RecordHeader flags/reserved、Trailer reserved 非零 → `UnsupportedFlags`；
- unknown record type → decode `InvalidRecordType`；
- schema 0 → decode `InvalidLength`；
- journalId padding 非零 → `UnsupportedFlags`；
- 旧 80B BatchHeader fixture → `InvalidLength`，不静默转换；
- 空 batch decode → `EmptyBatch`；
- wrong journal → `WrongIdentity`；
- 最大 batch number、最大 sequence、first+count overflow；
- Writer 默认固定前缀、max batch/seq Exhausted、invalid config。

仍保留的限制：

- allocation failure 分支已 fail-closed，但没有确定性 OOM 注入测试；不宣称已覆盖；
- `encode_journal_file_header` 对非法输入仍返回空 vector，属于后续接口改进，不影响本轮安全契约；
- 没有真实文件/崩溃恢复证据。

## 5. 源码差异

| 文件 | 变化 |
|---|---|
| `include/p03/journal_format.hpp` | 所有 batch API 绑定 `JournalFileHeader`；移除默认 limits；Header 前置声明顺序 |
| `src/journal_format.cpp` | Header limits 贯穿 validate/encode/decode；journalId padding、旧 80B、record/trailer flags 检查 |
| `include/p03/journal_writer.hpp` | 移除 public priming；config 绑定 Header；private test peer |
| `src/journal_writer.cpp` | 普通 Writer 固定 1/0；Header limits/identity 校验；异常 fail-closed |
| `tests/journal_format_tests.cpp` | Header API、golden、limits、flags、wrong journal、padding、旧 80B、decode 分支 |
| `tests/journal_writer_tests.cpp` | 固定前缀、throwing sink、Header limits、max boundaries、private test peer |
| `docs/M1D_JOURNAL_FORMAT.md` | 更新 Header limits/identity、208B、Phase B 状态 |
| `docs/M1D_PHASE_B_CONDITIONAL_FIX_REPORT.md` | 本报告 |

未修改 CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1、ADR、M1C 契约。

## 6. 验证结果

| 验证 | 结果 |
|---|---|
| Debug CTest | **401/401**；p03_tests 400/0/94,336 |
| Release CTest | **401/401**；p03_tests 400/0/94,336 |
| MSVC ASan CTest | **401/401**；p03_tests 400/0/94,336；stderr 空 |
| M1C Worker death test | 通过 |
| Adapter Ingress tests | 通过 |
| Phase B tests | 全部通过 |
| 残留 worker/helper 进程 | 0 |

## 7. TSan

TSan 未执行：环境无 `clang++`/`g++`/`clang`/`clang-cl`，WSL 无发行版，无 docker/podman；MSVC 无 TSan。Phase B Writer 仍是顺序 Writer，无线程。ASan 不替代 TSan。

## 8. 剩余 P2

1. 无确定性 OOM 注入测试；allocation failure 由源码 catch 保证 fail-closed。
2. `encode_journal_file_header` 非法输入仍返回空 vector，没有独立错误结果。
3. 完整 BusinessEvent/Decision/Intent codec 尚未实现。
4. 无真实文件、fsync、durable/ACK/recovered 恢复。
5. 无 Writer 线程/bounded queue/ACK 身份验证。
6. 无 JournaledDispatchGate/发送资格。
7. 无 TSan 结论。

## 9. Git 与证据

- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- 未提交、未 push
- 证据：`evidence-local/2026-12-04-m1d-b-conditional2/`
  - Debug/Release/ASan 日志
  - `pre-fix-conditional.txt`
  - `tsan-availability.txt`
  - `git-status.txt`、`tracked-diff.patch`
  - `checksums.sha256`

本轮完成 Conditional Repair，暂停等待最终审查。
