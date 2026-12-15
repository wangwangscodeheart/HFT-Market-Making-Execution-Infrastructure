# M1D Phase B 最终独立验收审查

日期：2026-12-04（Asia/Tokyo）。审查对象：M1D Phase B Conditional Repair。仅只读审查源码、测试和证据；未修改源码、测试、配置或既有报告。

## 1. 基线

| 项目 | 结果 |
|---|---|
| HEAD | `f1bb5ac46533f4f5d0f78d72077c6620f9ed446b` |
| `origin/main` | 同一 commit |
| 分支 | `main` |
| V1.1 | 未修改，哈希 `95edf48d...e2af` |
| ADR001–ADR010 | 10/10 哈希一致 |
| M1C 未提交成果 | 保持完整 |
| CoreLoop/LocalDispatchGate/OMS/Risk/Funds | 未修改 |
| `p03_persistence` | 仅 `p03_tests` 链接，未进入运行时 |
| 证据 checksums | 18/18 匹配 |

独立复跑：

- Debug CTest：**401/401**；p03_tests 400/0/94,336
- Release CTest：**401/401**；p03_tests 400/0/94,336
- MSVC ASan CTest：**401/401**；p03_tests 400/0/94,336；stderr 空
- Worker death test、Adapter Ingress 测试均包含并通过
- 残留 worker/helper 进程：0

## 2. 结论

**PASS（仅限 M1D Phase B；允许进入 Phase C 审批，不授予 Phase C 实施权限）**

未发现 P0 或 P1。存在若干 P2 验证/封装风险，均不阻断 Phase B。

## 3. R1：Recovery Priming

**通过。**

- `JournalWriterConfig` 已移除公共 `next_batch`/`written_sequence`；
- 普通 Writer 固定从 `next_batch=1, written_sequence=0` 开始；
- 最大 batch/sequence 测试通过 private `JournalWriterTestPeer`；
- `JOURNAL_WRITER_ordinary_construction_has_fixed_prefix_and_no_public_priming` 验证错误 `previous_last` 被拒绝、sink 为空、Poisoned；
- 不存在普通配置伪造任意前缀的公开路径。

P2 说明：`JournalWriterTestPeer` 是 header 中可见的 private friend。它不是 public 方法，但外部 TU 若自行定义同名 struct 仍可能触达 private 状态。建议后续用独立 test build 或更严格的测试隔离消除该名字泄露；不影响本轮 Phase B 逻辑结论。

## 4. R2：JournalLimits 强制绑定

**通过。**

- `validate_journal_batch`、`journal_batch_boundary`、`encode_journal_batch`、`decode_journal_batch` 接收 `JournalFileHeader`；
- 默认 `JournalLimits` 路径已移除；
- `JournalWriterConfig` 绑定 `JournalFileHeader`，Writer 不能独立放宽 limits；
- Writer 构造校验 Header journal identity、非零 created epoch 和 limits；
- Header limits 的精确最大值、低于 payload/batch、超过一个单位均有测试；
- `JOURNAL_FORMAT_header_limits_are_enforced_by_validate_encode_and_decode` 与 `JOURNAL_WRITER_limits_and_invalid_configuration_are_rejected` 覆盖实际拒绝分支。

## 5. 208B BatchHeader 与 Golden Bytes

**通过。**

- `journal_batch_header_size=208`；
- `journalIdLen[68]`、`journalId[72..199]`、`crc32[200]`、reserved[204]；
- 编码、解码、`M1D_JOURNAL_FORMAT.md` 和 golden bytes 一致；
- BatchHeader 的 journalId 与期望 `JournalFileHeader.journal` 比较，wrong journal 返回 `WrongIdentity`；
- journalId 有效长度后的 padding 必须为零；
- 旧 80B header 在 headerSize 检查处返回 `InvalidLength`，不会静默解释；
- FileHeader/BatchHeader/RecordHeader/Trailer 的完整 golden batch 使用硬编码 hex fixture，不调用生产 encode 生成 expected。

P2 说明：

1. `JournalFileHeader` 的 journalId padding（偏移 40+len..167）没有与 BatchHeader 一样显式检查；带非零 padding 且 CRC 正确的 FileHeader 仍可接受。建议 `decode_journal_file_header` 增加 zero-padding 检查。
2. 旧 80B fixture 目前是 80B header + 64B 尾部，足以测试 headerSize 拒绝，但不是完整旧 batch payload fixture。建议补一个独立旧格式完整 fixture。

## 6. H1 与 Writer 异常安全

**通过。**

- Sink 抛异常 → `SinkException`，Writer `Poisoned`，fault 记录，`written_sequence` 不推进；
- `bad_alloc` → `AllocationFailure`；其他 encode 异常 → `InternalFailure`；
- 部分 sink 写入失败不回滚，但 Writer 不报告完成；
- `written_sequence` 仅在完整写循环后推进；
- Poisoned/Exhausted 后 append 拒绝；
- throwing sink 测试验证 sink 只调用一次、无隐式重试；
- 预写 identity/sequence 失败时 sink 为空；
- partial sink failure 保留 `last_written`/`next_batch`。

P2：没有确定性 OOM 注入测试；allocation failure 仅由源码 catch 路径保证，文档已明确。

## 7. R3/P2 测试质量

已覆盖并通过：

- record/trailer flags/reserved；
- decode unknown type/schema 0；
- empty batch；
- wrong journal；
- journalId padding；
- old 80B header；
- max batch/sequence、first+count overflow；
- invalid WriterConfig；
- Header limits exact/one-short。

弱断言/遗漏：

1. `JOURNAL_FORMAT_decode_rejects_truncation_crc_and_length_corruption` 的 `bad_length` 只断言 `error != None`，且修改 payload length 会使 header CRC 同时失效；没有单独命中 `InvalidLength` 分支。建议用重算 header CRC 的 fixture 精确断言。
2. `encode_journal_file_header` 对非法输入返回空 vector，没有独立错误结果；不影响安全性，但接口诊断性不足。
3. 没有 FileHeader journalId padding 非零的测试（见 P2）。
4. 没有确定性 OOM 注入测试。
5. 完整 BusinessEvent/Decision/Intent codec 仍不存在；Phase B 使用合成 payload，报告中已明确。

## 8. 工程边界

- 未修改 CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1、ADR；
- M1C Worker 生命周期和 Adapter Ingress 测试仍通过；
- `p03_persistence` 没有链接 LocalRuntimeRunner/LocalAdapterSession 生产路径；
- 未实现真实文件 I/O、fsync、durable/ACK、Writer 线程、JournaledDispatchGate、M1E/M1F。

## 9. TSan

TSan 未执行：环境无 `clang++`/`g++`/`clang`/`clang-cl`，WSL 无 Linux 发行版，无 docker/podman；MSVC 19.44 不提供 TSan。Phase B Writer 仍是顺序 Writer；ASan 结果不替代 TSan。

## 10. 最终回答

1. R1 是否通过？**通过**。
2. R2 是否通过？**通过**。
3. R3 测试是否可信？**基本可信**；存在 P2 弱断言/遗漏，不阻断 Phase B。
4. Writer 异常安全是否通过？**通过**；OOM 注入测试缺失为 P2。
5. 是否存在遗留 P0/P1？**无 P0/P1**。
6. 是否具备进入 Phase C 的条件？**具备 Phase C 审批条件**，但不代表获得 Phase C 实施授权。

## 11. 证据

- 源码：`include/p03/journal_format.hpp`、`src/journal_format.cpp`、`include/p03/journal_writer.hpp`、`src/journal_writer.cpp`
- 测试：`tests/journal_format_tests.cpp`、`tests/journal_writer_tests.cpp`
- 报告：`docs/M1D_PHASE_B_CONDITIONAL_FIX_REPORT.md`、`docs/M1D_JOURNAL_FORMAT.md`
- 证据：`evidence-local/2026-12-04-m1d-b-conditional2/`（18/18 checksums）

本轮未修改源码、测试、配置或既有报告；只新增本验收审阅文档。未 commit、未 push。
