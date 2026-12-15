# M1D Phase B 最终独立审查

日期：2026-12-04（Asia/Tokyo）。审查对象：M1D Phase B Repair（Journal format + sequential Writer）。本轮只读源码、测试和证据；未修改源码、测试、格式规范或证据。

## 1. 基线核对

- 工作目录：`D:\HFT Market Making & Execution Infrastructure`
- HEAD：`f1bb5ac46533f4f5d0f78d72077c6620f9ed446b`
- `origin/main`：同一 commit
- 分支：`main`
- V1.1：未修改，SHA256 `95edf48d...e2af`
- ADR001–ADR010：10/10 哈希一致
- M1C 的未提交改动保持完整；`git diff` 未触及 CoreLoop、OMS、RiskEngine、FundsLedger、V1.1、ADR
- `p03_persistence` 只被 `p03_tests` 链接；没有进入 LocalRuntimeRunner/LocalAdapterSession 生产路径
- 证据 checksums：18/18 匹配
- 复跑结果：Release CTest 396/396；p03_tests 395/0/94,320
- ASan 证据：396/396；TSan 未执行

## 2. 结论摘要

Phase B 的普通路径、H1 的 sink 异常处理、H2 的 limits 传递、208B BatchHeader 和 golden bytes 都有实质性改进，但**仍存在两个 P1 契约问题**：

1. 公开的 Writer recovery priming 可以任意指定 `next_batch`/`written_sequence`，没有恢复证明；
2. Header limits 仍可通过 decode 的默认 `JournalLimits` 以及独立的 WriterConfig limits 绕过。

最终建议：**CONDITIONAL PASS**。完成下述 P1 条件后可进入 Phase C；当前不直接进入。

## 3. P1 问题

### P1-1 公开 recovery priming 可构造任意 Writer 前缀

文件：

- `include/p03/journal_writer.hpp:30-35`
- `src/journal_writer.cpp:9`
- `include/p03/journal_writer.hpp:63`

实际行为：

`JournalWriterConfig` 公开暴露：

```cpp
JournalBatchNumber next_batch{1}; // recovery priming only; no file proof here
JournalSequence written_sequence{0};
```

构造函数直接把它们写入 Writer 状态：

```cpp
written_sequence_(config_.written_sequence.value),next_batch_(config_.next_batch)
```

Writer 不要求任何 `RecoveryCertificate`、已验证文件前缀或 scanner 结果。

触发条件：

任何调用者可以构造：

```cpp
JournalWriterConfig config{
    writer,
    3,
    limits,
    {5},          // next_batch = 5
    {1000}        // written_sequence = 1000
};
```

然后提交 `batchNo=5, previous_last=1000` 的 batch。Writer 会接受并写入，snapshot 会呈现一个“连续”的 Writer 状态，但磁盘上并没有 batch 1–4 或 seq 1–1000 的可信前缀。

影响：

- 不是当前 Phase B 的持久化事实，因为 Phase B 没有真实文件和 durable ack；
- 但这是公开的异常/恢复入口，Phase C/D 若接入会允许伪造连续前缀；
- 违反“恢复发现的有效记录不自动代表 ACK，更不自动取得发送资格”的边界。

测试证据：

- `JOURNAL_WRITER_sequence_exhaustion_fail_closed_without_wrap` 使用该 priming 达到 max sequence；测试通过，但证明该公共入口确实能构造非零前缀。
- 没有测试“无恢复证明的 seed 被拒绝”。

最小修复建议：

- 从普通 `JournalWriterConfig` 移除 priming 字段；
- 用不可伪造的 `JournalRecoverySeed`/`RecoveryCertificate` 类型承载 recovered prefix，只有 recovery scanner 可以构造；
- 或保留字段但设为 private，测试通过专用 test peer 注入；
- Writer 正常构造只允许 `next_batch=1, written_sequence=0`；
- 增加“arbitrary seed rejected”测试。

### P1-2 Header limits 仍可被默认 limits 绕过

文件：

- `include/p03/journal_format.hpp:48-49,68,75`
- `src/journal_format.cpp:85-96,152-160,198-250`
- `include/p03/journal_writer.hpp:30-35`
- `src/journal_writer.cpp:34`

实际行为：

- `JournalFileHeader` 可声明 `max_record_payload`/`max_batch_bytes`；
- `journal_limits(header)` 能把这些值转成 `JournalLimits`；
- 但 `validate_journal_batch`、`encode_journal_batch`、`decode_journal_batch` 都允许**默认** `JournalLimits{}`；
- `decode_journal_batch` 只接收 `JournalId`，不接收 `JournalFileHeader`；
- `JournalWriterConfig` 的 limits 与 FileHeader limits 是两个独立字段。

触发条件：

文件头声明 `max_record_payload=512`，但调用者执行：

```cpp
decode_journal_batch(batchBytes, journalId); // 默认 1 MiB / 16 MiB
```

或 WriterConfig 使用默认/更大的 limits，而 FileHeader 声明更小。

影响：

- 可以接受/产生超出文件头声明上限的 batch；
- Phase B 的“Header limits 与实际校验一致”只在调用者主动传 `journal_limits(header)` 时成立；
- 存在绕过 Header limits 的公开调用路径，不满足“所有路径使用同一套有效 limits”。

测试证据：

- `JOURNAL_FORMAT_header_limits_are_enforced_by_validate_encode_and_decode` 通过手工传入限制；
- 没有测试“decode 使用默认 limits 绕过头声明”的路径；
- 没有测试 WriterConfig 与 FileHeader limits 不一致。

最小修复建议：

- 让 `decode_journal_batch` 接受 `const JournalFileHeader&`（或只接受 `JournalLimits` 且移除默认参数），强制使用 header-derived limits；
- `JournalWriter` 构造函数接受已验证的 `JournalFileHeader` 或 `JournalLimits` 绑定对象；
- 删除默认 limits 或提供 `DefaultJournalLimits` 明确命名的独立 API；
- 增加 Header-limit bypass 负向测试。

## 4. P2 问题

### P2-1 flags/reserved 测试不完整

代码已检查：

- FileHeader flags[20]/reserved[168..187]；
- BatchHeader flags[16]/reserved[204]；
- RecordHeader flags[8]/reserved[10]；
- Trailer reserved[56..63]。

测试只覆盖 FileHeader flags 和 BatchHeader flags（`JOURNAL_FORMAT_wrong_journal_and_flags_are_rejected`）；RecordHeader/Trailer 的 flags/reserved 目标分支没有独立测试。建议为 record/trailer 各增加一个“重新计算相关 CRC 后仍被拒绝”的测试。

### P2-2 unknown record type / schema 0 只测 validate，不测 decode

`JOURNAL_FORMAT_record_type_schema_and_sequence_overflow_are_rejected` 只调用 `validate_journal_batch`。`decode_journal_batch` 中 `InvalidRecordType`/`InvalidLength` 分支没有直接测试。建议构造带正确 CRC 的编码 batch，验证 decode 的对应错误分类。

### P2-3 allocation failure 没有确定性测试

`JournalWriter::append` 对 `std::bad_alloc` 捕获为 `AllocationFailure` 并 Poisoned，但测试未触发该分支。当前没有可注入 allocator 或确定性 OOM fixture；应在测试说明中标记为“实现策略已验证，运行时证据缺失”，或加入受控 allocator 注入。

### P2-4 journalId 填充字节未校验

`decode_journal_batch` 读取 `journalIdLen` 后的有效字节，但没有要求 `journalId[72+len..199]` 为零。带非零 padding、正确 CRC 的 batch 会被接受；不构成越界，但格式 canonicalization 不严格。建议检查 padding 或明确允许任意 padding。

### P2-5 FileHeader encode 失败只返回空 vector

`encode_journal_file_header` 对非法 journal/limits 返回空 vector，没有错误分类；调用者无法区分“非法输入”“空 header”“分配失败”。建议改为 result 类型或明确文档化“空 vector 即非法输入”，并补测试。

### P2-6 旧 80B 格式拒绝证据

当前 `journal_batch_header_size=208`，decode 检查 header size；旧 80B 会返回 `InvalidLength`，不会静默解释。建议增加一个固定旧 80B fixture 的负向测试，证明“旧格式不被解释成新格式”。版本仍为 1，Phase B 未发布，但应在格式文档中明确 208B 是 v1 最终布局。

### P2-7 Priming 配置的构造边界未覆盖

已测试 `next_batch=0` 拒绝，但没有测试 `next_batch`/`written_sequence` 任意不一致 seed 的接受行为；这正是 P1-1 的入口。修复 P1 时应同时补测试。

### P2-8 Writer append 之外的参数构造异常

`JournalWriter::append(JournalBatch batch)` 按值接收；如果调用者构造/复制 `JournalBatch` 时抛异常，异常发生在进入 Writer 前，Writer 状态保持不变。这是合理的，但没有测试；建议文档说明该边界。

## 5. 已修复并通过验证的项目

### H1

- sink 抛异常 → `SinkException` + Poisoned + fault；`JOURNAL_WRITER_throwing_sink...` 验证 sink 只调用一次、written 不推进、后续 append 返回 Poisoned。
- `bad_alloc` → `AllocationFailure`；其他 encode 异常 → `InternalFailure`。
- 部分写入失败保留 `last_written`/`next_batch`；`JOURNAL_WRITER_sink_failure_preserves...` 验证。
- 预写 identity/sequence 失败时 sink 为空；`JOURNAL_WRITER_prewrite...` 验证。
- `written_sequence` 只在完整写循环后推进；源码 `journal_writer.cpp:47-51`。

### H2

- `JournalLimits` 已贯穿 validate/encode/decode/WriterConfig；
- exact/one-short/mismatch 测试通过；
- 但仍存在 P1-2 的绕路。

### 208B BatchHeader

- 实际 header size 208；journalIdLen[68]、journalId[72..199]、crc32[200]、reserved[204]；
- golden batch bytes 与 encode 完全相等；decode 校验 journalId 和 CRC；
- wrong journal 返回 `WrongIdentity`；
- 空/超长 identity 拒绝；
- 旧 80B 不会静默解释（header size 检查）。

### Golden bytes

- FileHeader/BatchHeader/RecordHeader/Trailer 由硬编码 hex fixture 整体比较；
- 没有调用生产 encode 生成 expected；
- 仅一个 `empty_batch_bytes` 测试 helper 使用生产 `journal_crc32`，不属于 golden fixture。

### Writer 状态机

- 正常 append、短写、零进展、sink 失败、sink 异常、identity/sequence 错误、invalid batch、limits 错误；
- `Exhausted` 后拒绝 append；max batch/seq 不产生 0 回绕；
- `produced/written` 关系和不推进 written 的失败路径已验证；
- 但 recovery priming 暴露 P1-1。

## 6. 最终回答

1. **H1 是否彻底修复？**
   源码层面是：sink/encode 异常均 fail-closed，written 不在未完整写入时推进。仍有 allocation failure 缺少确定性测试（P2-3）。

2. **H2 是否彻底修复？**
   **否。** limits 已传递，但默认 limits 和独立 WriterConfig 仍可绕过 FileHeader limits（P1-2）。

3. **208B 格式是否正确？**
   是。编码、解码、文档和 golden bytes 一致；旧 80B 被 header size 拒绝。

4. **Golden bytes 是否真正独立？**
   是。预期 hex 不调用生产 encode；完整字节比较。`empty_batch` helper 使用生产 CRC，但不属于 golden fixture。

5. **Writer 状态机是否满足异常安全契约？**
   主要满足；但公开 recovery priming 允许任意前缀（P1-1）。H1 本身不再是阻断项。

6. **新增测试是否足够可信？**
   比修复前显著增强，但仍缺 record/trailer flags、decode unknown/schema、OOM 注入、Header-limit bypass、priming 拒绝和旧 80B fixture（P2）。

7. **是否存在 P0/P1？**
   没有发现 P0。存在两个 P1：P1-1 recovery priming、P1-2 Header limits bypass。

8. **Phase B 是否正式具备验收条件？**
   **CONDITIONAL PASS**：修复 P1-1/P1-2 并补对应测试后可验收。

9. **是否建议进入 Phase C？**
   **当前不建议。** 完成 P1 条件后再进入真实文件/fsync/durable/ACK 阶段。

## 7. 最小验收条件

1. 移除或封装 Writer recovery priming；普通 Writer 只允许从 `(next_batch=1, written=0)` 构造；恢复 seed 必须带不可伪造的 recovery proof。
2. 让 decode/encode/Writer limits 强制来自已验证的 `JournalFileHeader`（或移除默认 limits），禁止默认 limits 绕过。
3. 增加：
   - Header-limit bypass 负向测试；
   - record/trailer flags/reserved 测试；
   - decode unknown type/schema 0；
   - priming 任意 seed 拒绝；
   - 旧 80B fixture 拒绝；
   - allocation failure 策略测试或明确不可测说明。
4. 重跑 Debug/Release/ASan；TSan 仍按环境限制记录。

## 8. 审查证据

- 源码：`include/p03/journal_format.hpp`、`src/journal_format.cpp`、`include/p03/journal_writer.hpp`、`src/journal_writer.cpp`
- 测试：`tests/journal_format_tests.cpp`、`tests/journal_writer_tests.cpp`
- 修复报告：`docs/M1D_PHASE_B_REPAIR_REPORT.md`
- 格式：`docs/M1D_JOURNAL_FORMAT.md`
- 证据：`evidence-local/2026-12-04-m1d-b-repair/`（18/18 checksums）
- 本轮未修改任何源码、测试、格式规范或证据；未提交、未 push。
