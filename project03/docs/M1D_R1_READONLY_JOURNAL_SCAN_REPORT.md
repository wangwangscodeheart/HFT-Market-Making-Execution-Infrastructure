# M1D-R1 Report: Read-Only Journal Scan

日期：2026-12-06（Asia/Tokyo）。本轮实现独立、只读、有界、可测试的 Journal 扫描；不改 Writer/Worker/Admission/JournalFile 已封板语义，不生成 ACK/Certificate/发送资格，未进入 R2-R5。

## 1. Git 基线与修改

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 新增：`include/p03/journal_scan.hpp`、`src/journal_scan.cpp`、`tests/journal_scan_tests.cpp`（26 专项）；`tests/journal_worker_crash_tests.cpp` 增加 R1 扫描断言；`CMakeLists.txt` 注册 scanner 到 `p03_persistence`/`p03_persistence_test` 与测试源。
- C2 Writer、JournalFile、Admission、Core/OMS/Risk/Funds、V1.1、ADR001–010 无本轮改动（`journal_worker.cpp` 的既有 diff 为 C3-D P1-1 历史成果，未在本轮修改）。
- 源码清单 `009f8bdafd72ec003404d28630e1fedbff2e1d624b3f8f3b364dd18ca210be3a`（Debug/Release 同源，对应最终交付树）。

## 2. 复用的正式 Journal 格式

完全复用 `journal_format.*`：header=192B、batch header=208B、record header=32B、trailer=64B；magic/version/length/flags/CRC；record type 1..6；`journal_max_record_payload`/`journal_max_batch_bytes`/`journal_max_records_per_batch`；未新增或放宽任何格式/兼容规则。

## 3. Scanner API 与事实边界

- `journal_scan_bytes(std::span<const std::byte>, limits)`：纯内存、无 I/O；分配（decoder 的 payload/boundary 拷贝）受 `max_file_bytes` 与格式上限约束，不存在按不可信长度无界分配。
- `journal_scan_file(path, limits)`：`GENERIC_READ` + **share mode 0** 独占只读打开；64 位 `GetFileSizeEx`；1 MiB 分块 `ReadFile`；读取后再次校验文件大小与 last-write time，变化则 `UnstableInput`。RAII 关闭句柄。
- `detail::JournalScanSource`：仅 test-only 读取 seam（短读/零进度/读错/不稳定注入）；生产使用真实 Win32 source。
- 事实边界：Scanner 只报告“本次只读扫描验证的文件事实”；不报告/推断 Write/Sync/Durable/ACK，不产生任何可授权/可发送字段。

## 4. 可信可解析前缀定义

`verified prefix` = 合法 Header + 连续、CRC/尾标有效、identity/epoch 匹配的完整 Batch：
- 首个 Batch 必须 `batchNo=1`、`prevLast=0`；
- 后续 `batchNo=prev.batchNo+1`、`prevLast=prev.last`；
- `writer.journal == header.journal`、`writer.writerEpoch == header.createdWriterEpoch`；
- 任一失败即停止，不跳过、不取 maxSeq、不自动修复/截断。

`recoveredSeq`/`verified_sequence` = 最后已验证 Batch 的 lastSeq；空 Journal 为 0 且无 boundary（不伪造）。

## 5. 状态与尾部分类

- 成功：`Empty`（header-only）、`Clean`（≥1 batch 且恰在 batch 尾结束）、`TailIncomplete`（最终末条记录/尾标结构截断）。
- 内容失败：`InvalidHeader`、`Corrupt`、`SequenceGap`、`DuplicateSequence`、`SequenceConflict`、`IdentityMismatch`、`EpochMismatch`、`OffsetOverflow`。
- I/O/资源失败：`FileTooLarge`、`ReadFailed`、`ZeroProgress`、`AllocationFailure`、`UnstableInput`。
- 尾部：`None` / `IncompleteFinal`（仅 decoder `Truncated` 的最终尾部）/ `Corruption` / `Unknown`。
- `r2_eligible` 仅对 `Clean/Empty/TailIncomplete` 为 true；其余 false。I/O/不稳定结果清空 verified boundary/sequence/batches，避免被误用。
- 未知 record type → decoder `InvalidRecordType` → `Corrupt`。长度/整数溢出由 decoder 与 scanner 双重检查。

## 6. 只读与资源有界证明

- 仅 `CreateFileW(GENERIC_READ, share 0, OPEN_EXISTING)` + `ReadFile`；**无 WriteFile/FlushFileBuffers/截断/删除/重命名/CRC 修复**。
- `max_file_bytes` 默认 64 MiB；超限在分配前返回 `FileTooLarge`；读循环 1 MiB 分块，短读继续、零进度 `ZeroProgress`、读错 `ReadFailed(os_error)`；分配失败捕获 `bad_alloc/length_error` → `AllocationFailure`。
- 64 位偏移；`consumed==0`/超出剩余/序号溢出 → `OffsetOverflow`。
- 测试在真实只读文件上扫描并比较前后字节一致；重复扫描结果一致。

## 7. 关键故障测试（26/26 PASS）

合法/空/单批/多批；Header 截断/magic/version/CRC；record length/CRC；trailer 缺失；partial record；partial final tail 保留已验证前缀；中段 CRC 损坏（不越过后继续）；Sequence gap/duplicate/conflict；Identity/Epoch mismatch；大长度；ReadFailed/ZeroProgress/短读/UnstableInput/FileTooLarge/缺失文件；真实只读文件零字节变化与重复一致。

## 8. C3-E3 崩溃样本扫描结果（8/8）

| 场景 | R1 状态 | verified |
|---|---|---|
| admission_only | Empty | 0 |
| partial_record / partial_trailer | TailIncomplete | 0 |
| batch_written_no_sync | Clean | 1 |
| synced_before_publish | Clean | 1 |
| durable_published_no_ack | Clean | 1 |
| acked_then_crash | Clean | 1（字节与未 ACK 完全相同） |
| queued_residue | Clean | 1（仅 batch1） |

重要：对进程崩溃样本返回 `Clean` 仅表示**文件字节**是完整可解析前缀，**不**表示崩溃前已 Sync/Durable/ACK；这些进程内事实已随崩溃丢失（E3 检查点证据负责区分）。

## 9. 独立执行结果（本轮新构建）

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug | **591/591 PASS**；aggregate 589 / 0 failed / 97,037 | `evidence-local/2026-12-06-m1d-r1/`（exit 0） |
| Release | **591/591 PASS**；aggregate 589 / 0 failed / 97,039 | `…-m1d-r1-release/`（exit 0） |
| MSVC ASan | **591/591 PASS**；aggregate 589 / 0 failed / 97,031；stderr 0、无 marker | `…-m1d-r1-asan/`（exit 0） |

专项：R1 26/26、E3 crash 8/8、Worker 69/69、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 40/40、Ingress/Adapter 47/47、Worker death 1/1；/W4 /WX 零告警。ASan Parent 与 crash child 均依赖 `clang_rt.asan_dynamic-x86_64.dll`。TSan 未执行。

## 10. 风险分级

- **P0/P1：无。** 未发现虚假 durable/ACK、越界前缀、半记录误判、预算/资源突破。
- **P2**：仅支持 Windows 独占只读打开（活动写入文件会被拒绝扫描，符合稳定性契约但限制在线扫描）；`max_file_bytes` 为调用方策略（默认 64 MiB）；无长期 Soak/TSan；真实磁盘/掉电/torn write 不在本轮证据范围。
- **P3**：失败 offset 粒度为 Batch 起点（decoder 不返回子记录偏移）；同 boundary 不同 payload 的内容级冲突需 R2 结合记录内容判定；Scanner 不持久化任何扫描结果。

## 11. 结论与 R2 前置条件

Scanner 只报告经完整验证的连续文件事实；对损坏/不确定/无法证明的持久化性质 fail-closed；不将最大可解析序号变成发送许可。26 专项 + 8 崩溃样本 + 全量回归通过。

**具备进入 R2（CoreState 重放评估）的前置条件。PASS**（不自动进入 R2，不生成 RecoveryCertificate，不创建 JournaledDispatchGate）。
