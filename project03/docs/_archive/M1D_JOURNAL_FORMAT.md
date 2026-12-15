# M1D Journal Wire Format v1

日期：2026-12-04（Asia/Tokyo）。本文只定义 M1D 阶段 B 的字节格式和边界；没有实现真实文件、fsync、durable ACK、Writer 线程或发送资格。

## 1. 原则

- 显式 little-endian 编解码，不直接写 C++ 内存布局；
- 所有长度、数量、序号在分配前检查；
- 记录/payload/batch 分别有上限，FileHeader 是有效 limits 的权威来源；
- CRC32 用于损坏检测，不是密码学认证；
- 只有完整 `BatchTrailer` 才是提交边界；
- 文件头和每个 `BatchHeader` 都绑定 `journalId`；解码时 batch journalId 必须与期望值一致；有效长度后的 padding 必须为零；
- 未知版本、未知记录类型、非法长度、重复/空洞序号、非零 flags/reserved 均拒绝；
- 不把 `flush`、写入调用成功或 CRC 通过等同于持久化。

## 2. 固定尺寸

| 结构 | 字节数 | 关键字段（offset） |
|---|---:|---|
| `JournalFileHeader` | 192 | magic[0..7]、version[8]、headerSize[12]、journalIdLen[16]、flags[20]、createdWriterEpoch[24]、maxRecordPayload[32]、maxBatchBytes[36]、journalId[40..167]、reserved[168..187]、crc32[188] |
| `BatchHeader` | 208 | magic[0..7]、version[8]、headerSize[12]、flags[16]、recordCount[20]、writerEpoch[24]、batchNo[32]、firstSeq[40]、lastSeq[48]、prevLastSeq[56]、recordsBytes[64]、journalIdLen[68]、journalId[72..199]、crc32[200]、reserved[204] |
| `RecordHeader` | 32 | magic[0..3]、recordType[4]、schemaVersion[6]、flags[8]、reserved[10]、seq[12]、payloadLen[20]、payloadCrc[24]、headerCrc[28] |
| `BatchTrailer` | 64 | magic[0..7]、version[8]、trailerSize[12]、writerEpoch[16]、batchNo[24]、lastSeq[32]、recordCount[40]、recordsBytes[44]、recordsCrc[48]、trailerCrc[52]、reserved[56..63] |

Magic：

- File：`P03JNL1\0`
- Batch：`P03BAT1\0`
- Record：`REC1`
- Trailer：`P03END1\0`

## 3. 约束

- `journalId` 非空且不超过 128 字节；BatchHeader 中的 journalId 必须与期望值完全一致；有效长度后的 padding 必须为零；
- `createdWriterEpoch` 非零；
- FileHeader 的 `maxRecordPayload` / `maxBatchBytes` 是有效 limits 的权威来源，必须通过 `JournalFileHeader` 进入 validate/encode/decode；
- `record payload` 不超过 Header 声明的 max record payload，默认 1 MiB；
- batch 记录区不超过 Header 声明的 max batch bytes，默认 16 MiB；
- 每批 1–4096 条记录；
- `firstSeq = prevLastSeq + 1`；
- 记录序号严格连续，`lastSeq = firstSeq + recordCount - 1`；
- 不允许序号 0、空洞、重叠、回绕；
- `uint64_t` 溢出在编码前拒绝，不产生 0 回绕；
- `recordType` 只接受已定义值：TxInput、TxDecision、DispatchIntent、ReservationDelta、StateDigest、RecoveryMarker；
- flags/reserved 必须为 0；未知 version/magic/record type/非法长度/CRC 错误均失败；
- batch 解码返回 `consumed` 并允许调用者检查后续 batch；尾随字节由恢复扫描器处理，不静默忽略；
- 旧 80B BatchHeader 明确拒绝（headerSize 必须为 208）。

## 4. CRC 覆盖

| CRC | 覆盖 |
|---|---|
| `JournalFileHeader.crc32` | 整个 192 字节文件头，CRC 字段以 0 计算 |
| `BatchHeader.crc32` | 整个 208 字节 batch header，CRC 字段以 0 计算 |
| `RecordHeader.headerCrc` | 整个 32 字节 record header，CRC 字段以 0 计算 |
| `RecordHeader.payloadCrc` | 该记录 payload 原始字节 |
| `BatchTrailer.recordsCrc` | 整个记录区（所有 RecordHeader+Payload 拼接） |
| `BatchTrailer.trailerCrc` | 整个 64 字节 trailer，CRC 字段以 0 计算 |

## 5. 批次身份与 limits

- 文件头和 BatchHeader 都绑定 journalId；每个 batch 通过 `journalId + writerEpoch + batchNo + first/last/prev` 绑定到文件身份。
- `validate_journal_batch`、`encode_journal_batch`、`decode_journal_batch` 都接收 `JournalFileHeader`，不再接受默认 `JournalLimits`；错误 journal 返回 `WrongIdentity`。
- `JournalWriterConfig` 绑定 `JournalFileHeader`，普通 Writer 只从 `next_batch=1, written_sequence=0` 开始；没有公共 recovery priming。测试访问通过 private test peer，不属于生产 API。
- FileHeader 的 limits 由 `journal_limits()` 转为内部 `JournalLimits`，由各路径使用；Header 的 limits 必须合法且不超过全局上限。

## 6. Phase B 状态

已实现并经测试：

- 文件头/批次编码与解码；
- CRC32、golden byte fixtures；
- 格式边界、长度、截断、CRC、序号、flags/reserved 和 batch 校验；
- 动态 FileHeader limits 在 validate/encode/decode 中生效；
- journalId 与 writerEpoch 身份校验；wrong journal、padding 非零拒绝；
- 空 batch、unknown type、schema 0、旧 80B header 拒绝；
- 顺序 Writer 的 produced/written 基础；
- 无公共 recovery priming；普通 Writer 固定从 `(next_batch=1, written=0)` 开始；
- 短写、零进展、I/O 失败、sink 抛异常、sink 契约失败；
- Writer identity/sequence/limits 失败 fail-closed；
- max batch/sequence 进入 `Exhausted`，不产生 0 回绕。

未实现：

- 真实 Windows 文件；
- `CreateFile`/`WriteFile`/`FlushFileBuffers`；
- durable/acknowledged/recovered 前缀；
- Writer 线程与 bounded queue；
- ACK 身份验证；
- 进程崩溃恢复；
- DispatchGate/JournaledDispatchGate；
- 完整 BusinessEvent payload codec（Phase B 的格式测试使用合成 payload）。
