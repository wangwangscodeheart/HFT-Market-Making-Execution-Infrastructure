# M1D-R2-B1 Report: Business Event Journal Codec

日期：2026-12-06（Asia/Tokyo）。本轮仅实现独立 Codec 与测试；未接生产写路径、未启动 Worker/File/CoreLoop、未实现重放/Snapshot/证书/发送。

## 1. Git 基线与实际改动

- 仓库 `D:\HFT Market Making & Execution Infrastructure`；`main`；HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`。
- 新增：`include/p03/business_journal_codec.hpp`、`src/business_journal_codec.cpp`、`tests/business_journal_codec_tests.cpp`；`CMakeLists.txt` 将 codec 编译进 `p03_persistence`/`p03_persistence_test` 并注册测试。
- 最小生产头改动：`include/p03/reference_data.hpp` 增加 `TradingCalendar::windows()` **只读访问器**（+2 行）。原因：calendar windows 为 private，无法从 `CoreConfig` 序列化；若只记录 `version()` 会丢失影响 `SessionPoint` 校验的窗口。影响分析：内联 const accessor，无行为/ABI/调用方变化，不改变业务语义。
- 未改：C2 Writer/ACK、C1 格式、JournalWorker、Admission、CoreLoop、OMS、Risk、Funds、V1.1、ADR001–010。
- 源码清单 `2d4328df…ccf76`（Debug/Release 同源）。

## 2. 完整业务事件映射（16 种，稳定 event_kind）

| kind | 事件 | 编码字段（全部） |
|---|---|---|
|1|SubmitOrder|intent(account,instrument,day,side,offset,price,quantity)、session(civil_date,second,trading_day)、opt client_id(producer,value)、opt strategy(value)|
|2|ReferenceMark|price|
|3|WorkingReport|EvidenceHeader(order,account,day,stamp)|
|4|CumulativeReport|header + quantity|
|5|TerminalReport|header + proof(kind,opt exact_quantity)|
|6|TradeReport|Trade(key 5 字段,order,instrument,side,offset,quantity,price)+stamp+channel|
|7|RequestCancel|order|
|8|CancelReport|header + action + state|
|9|OrderTimeout|order|
|10|KillRequested|—|
|11|DayBoundary|next_day|
|12|ObservePosition|day,observation_id,reported[4],account,instrument,origin,metadata,shape|
|13|ObserveSettlement|day,record_id,reported_total,account,origin,metadata|
|14|ObserveFunds|account,day,position_epoch,snapshot_id,external_available,origin,coverage[],metadata|
|15|RequestFutureOperation|operation|
|16|LocalRuntimeFault|scope(account,exchange,instrument,day,position_epoch),instance,fault(reasons,latch_version,loss_generation)|

`EvidenceStamp` 编解码含 origin/source/epoch/opt sequence/comparable；`ObservationMetadata` 含 source/profile/scope/currency/request_begin/response_end。**不使用 `variant::index()`**；event_kind 为显式持久化常量。Reject/Blocked/NotImplemented 输入同样可编码（含非法业务身份，Codec 只做结构校验）。

## 3. Schema v1 布局

每个 payload（`JournalRecord.payload`）以 `u16 schema=1` + `u16 record_kind` 开头；外层 `JournalRecord.type` 与 `schema_version` 由 Producer 设置（v1）。编码统一小端、定宽、无 padding、无 C++ 内存布局；整数用 `bit_cast` 保持位模式。
- **TxInput**：schema,kind=1,event_kind,event_seq(u64),logical_time(u64),事件字段。
- **TxDecision**：schema,kind=2,event_seq,input_batch(u64),input_last_sequence(u64),error(u16),applied(u8),admission(u16),command(instance/serial),core_sequence,ingress_sequence,opt order(id),opt cancel(id)。StepResult 之外不制造字段；reservation 不在 StepResult 中，故不编码（重放由 ID/订单确定性导出）。
- **StateDigest**：schema,kind=5,through_event_seq,core_sequence,canonical_crc32(u32),canonical_size(u64),config_digest(u32),trading_day(i32),anchor_epoch(u64)。
- **RecoveryMarker**：schema,kind=6,run_id,initial_event_seq,initial_canonical_crc32,recovery_epoch,loss_generation,latch_version,config_length(u32)+完整 canonical config bytes,config_digest(u32)。config 覆盖 instance/next_order/Contract/Calendar(windows)/Anchor/Risk/Capacity/Strategy/TradeMode；marker 上限 64 KiB。
- 字符串：u16 长度 + UTF-8，上限 128（`shape` 128 以内）；vectors：calendar windows≤256、coverage≤4096；payload≤1 MiB、batch≤16 MiB（外层不变）。

## 4. 解码拒绝规则

`BusinessCodecError`：`UnsupportedSchemaVersion`、`UnknownRecordType`、`UnknownEventKind`、`TruncatedPayload`、`InvalidLength`、`InvalidEnum`、`InvalidField`、`TrailingBytes`、`LimitExceeded`、`ArithmeticOverflow`、`AllocationFailure`、`IdentityMismatch`。
- 未知 schema/record kind/event kind → 拒绝（不猜测旧版本）；尾部多余字节 → `TrailingBytes`；字符串/长度/计数超限 → `InvalidLength/LimitExceeded`；enum 越界 → `InvalidEnum`；布尔/flag 非 0/1、present ID 无效 → `InvalidField`；marker config CRC 不符 → `IdentityMismatch`。
- 失败时 `value` 为 `std::nullopt`（三个 decode result 均 optional），不返回半构造业务事实；解码只做结构校验，业务身份/规则由 CoreLoop 重放验证；不执行状态转移、不产生 ACK/Durable/发送。

## 5. 资源与异常安全

- 解码先校验 span 上限与各长度/计数，再分配；字符串 ≤128，窗口 ≤256，coverage ≤4096；Marker ≤64 KiB，payload ≤1 MiB；`Reader` 的取数/取长均检查剩余字节；trailing 严格拒绝。
- 编码失败不修改输入（const），超限返回 `LimitExceeded/InvalidLength`；`bad_alloc/length_error` → `AllocationFailure`；`TradingCalendar` 构造异常 → `InvalidField`。
- 32 位整数溢出保护通过 `checked_size`/长度检查实现；64 位平台上部分溢出分支不可达，保留防御。
- 大 coverage（4096 项）往返与 100 次重复解码通过（ASan 无泄漏）。

## 6. Golden Vector（Debug/Release/ASan 同一断言）

- `KillRequested, event_seq=1, time=0x0102030405060708`：
  `01 00 | 01 00 | 0A 00 | 01 00 00 00 00 00 00 00 | 08 07 06 05 04 03 02 01`
- `ReferenceMark price=5, event_seq=2, time=0`：
  `01 00 | 01 00 | 02 00 | 02 00 00 00 00 00 00 00 | 00 00 00 00 00 00 00 00 | 05 00 00 00 00 00 00 00`
- `BUSINESS_CODEC_batch_compatibility`：两个 TxInput payload 装入正式 `JournalBatch`，`encode_journal_batch`/`decode_journal_batch` 后逐条 codec 解码成功，证明外层 C1/C2 格式未变即可承载业务 payload。

## 7. 测试与独立执行结果

20 个专项：全 16 事件 round-trip、SubmitOrder optional 缺失、Decision/Digest/Marker、batch 兼容、golden、字符串/整数边界、未知 schema/record/event、截断、trailing、非法长度/enum/ID、markers limits、config CRC、稳定性/区分性、4096 coverage。

| 配置 | 结果 | 证据 |
|---|---|---|
| Debug | **611/611 PASS**；aggregate 609 / 0 failed / 97,266 | `evidence-local/2026-12-06-m1d-r2b1/`（exit 0） |
| Release | **611/611 PASS**；aggregate 609 / 0 failed / 97,278 | `…-m1d-r2b1-release/`（exit 0） |
| MSVC ASan | **611/611 PASS**；aggregate 609 / 0 failed / 97,262；stderr 0、无 marker | `…-m1d-r2b1-asan/`（exit 0） |

专项：Codec 20/20、R1 Scanner 26/26、E3 crash 8/8、Worker 69/69、Admission 24/24、Queue+Wake 10/10、C2 ACK 11/11、C1 40/40、Ingress/Adapter 47/47、death 1/1；/W4 /WX 零告警。ASan 依赖 `clang_rt.asan_dynamic-x86_64.dll`。TSan 未执行。

## 8. 剩余风险

- **P0/P1：无。**
- **P2**：为序列化 calendar 增加了只读 accessor（无行为变化，需评审确认最小改动可接受）；CRC32 非密码学、仅用于分歧检测；本轮不实现 Producer/Replay/Snapshot，R2-B2 需生产接线授权；无 fuzz/长期 Soak。
- **P3**：reservation id 不在 StepResult，未编码（由重放确定性导出）；32 位平台溢出分支在 64 位不可达；`StateDigest` 的 canonical CRC 由后续 Replay 计算，本轮只编码字段。

## 9. 是否具备进入 R2-B2 的条件

**Codec 层具备。** 所有 16 事件、4 种记录、配置/锚点、严格拒绝、Golden 与 Debug/Release/ASan 已验证；外层 Journal 格式未变。进入 **R2-B2（生产 JournalCoordinator/Step 编排）仍需单独授权**，并必须遵守 R2-B0 的“input durable+ACK 之后才 step”顺序，且不得引入发送路径。

**结论：PASS**（R2-B1 Codec 完成；不自动进入 R2-B2）。
