# M1D Phase C C2-C Report: Owner ACK

日期：2026-12-05（Asia/Tokyo）。本轮完成 C2-C1/C2-C2；未实现 ACK 持久化、JournaledDispatchGate、Writer Thread、Recovery 或发送资格，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1/ADR、Core/OMS/Risk/Funds/LocalDispatchGate 未修改。
- C1/C2-B 全部证据保留。

## 2. ACK API

```text
enum class JournalAckStatus {
    Accepted, Duplicate, Stale, WrongIdentity, WrongEpoch,
    InvalidBoundary, NotDurable, FutureBoundary
};

struct JournalAckResult {
    JournalAckStatus status;
    JournalWriterState state;
    std::uint64_t acknowledged_sequence;
};

JournalAckResult JournalWriter::acknowledge(
    const JournalDurabilityAcknowledgement&);
```

Snapshot 新增：

```text
acknowledged_sequence
last_acknowledged
```

复用现有 `JournalDurabilityAcknowledgement`，未引入第二套 token。

## 3. 校验顺序

`journal_writer.cpp:110-132`：

1. journal identity；
2. WriterEpoch；
3. batch / durable seq 非零；
4. `last_durable` 存在；
5. 是否超过 durable；
6. batch 与 seq 是否精确匹配最新 durable boundary；
7. 旧边界 → Stale；
8. 当前边界重复 → Duplicate；
9. 最新 durable boundary → Accepted。

身份/epoch 在 stale 判断之前；错误身份的旧 ACK 不会被当作合法旧 ACK。

## 4. acknowledged prefix

```text
0 <= acknowledged <= durable <= written <= produced
```

- ACK 不自动由 `sync_durable` 产生。
- 只接受当前 `last_durable` 精确 boundary。
- ACK 不改变 produced/written/durable。
- ACK 不调用 append、sync、WriteFile、FlushFileBuffers。
- ACK 不修改 JournalFile 状态。
- ACK 不持久化、不生成 Journal 记录、不授予发送资格。
- 旧 ACK 不回退；重复 ACK 幂等。
- Poisoned 后仍可 ACK 已冻结 durable boundary；不能 ACK 未 durable boundary。
- Exhausted 后仍可 ACK 已 sync 的最新 durable boundary；append 仍 CounterExhausted。

## 5. Poisoned 后 ACK

### append 失败

- batch1 durable；
- batch2 部分写入后失败 → Poisoned，written=1，durable=1；
- ACK batch1 Accepted，ack=1，Writer 仍 Poisoned；
- ACK batch2 FutureBoundary，ack 不变；
- append 继续 Poisoned，sync Poisoned；
- sink sync 次数不再增加。

### sync 失败

- batch1 durable；
- batch2 complete written，sync 失败 → Poisoned，written=2，durable=1；
- ACK batch1 Accepted，ack=1，Writer 仍 Poisoned；
- ACK batch2 FutureBoundary；
- 再次 sync Poisoned，无额外 sink 调用。

## 6. Group Commit ACK

三个连续 Batch 完整写入后一次 sync：

- durable 到 C；
- ACK C Accepted，ack=C；
- ACK B Stale，ack 不回退；
- 重复 ACK C Duplicate；
- 无额外 sink sync/write；
- durable/written/produced 不变。

C2-A 的“只接受最新 durable boundary”保持不变；中间 B 不推进 acknowledged。

## 7. Stale / Duplicate / 错误分类

| 场景 | 结果 |
|---|---|
| 当前最新 durable 重复 ACK | Duplicate |
| 更旧合法边界 ACK | Stale，不回退 |
| 错 journal identity | WrongIdentity |
| 错 WriterEpoch | WrongEpoch |
| batch/seq 为 0 | InvalidBoundary |
| batch 等于最新但 seq 不匹配 | InvalidBoundary / FutureBoundary（取决于 seq 是否超过 durable） |
| 超过 durable | FutureBoundary |
| 无 durable | NotDurable |

可信范围：实现只保留 `last_durable` 与 `last_acknowledged`，不保存完整历史 Batch 索引。较旧 ACK 被保守归类为 Stale，不证明其历史 boundary 真实性，但不会改变任何前缀；这是安全的最小设计。

## 8. 真实文件零 I/O

`JOURNAL_WRITER_ack_real_file_does_no_io`：

- 真实 CREATE_NEW + FileHeader；
- 完整 Batch；
- 成功 FlushFileBuffers；
- 清零受控 WriteFile/FlushFileBuffers 计数；
- Owner ACK；
- `WriteFile` / `FlushFileBuffers` 计数保持 0；
- JournalFile 仍 Ready；
- acknowledged=1；
- 关闭后文件字节与 ACK 前一致，正式解码通过。

这证明 ACK 不触发文件 I/O；不是掉电耐久性证据。

## 9. 测试结果

| 验证 | 结果 |
|---|---|
| C2-C 专项 | **50/50** |
| Debug 全量 CTest | **471/471** |
| Debug aggregate | 470 cases / 0 failed / 94,903 assertions |
| Release 全量 CTest | **471/471** |
| Release aggregate | 470 cases / 0 failed / 94,903 assertions |
| MSVC ASan 全量 CTest | **471/471**；exit 0；34.64s；stderr 0 字节；无 ASan marker |
| C1 file-related 回归 | **40/40** |
| Phase B/C0 + Writer 回归 | **61/61** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行；C2-C 无线程。

## 10. 缺陷与剩余风险

- 无 P0/P1。
- ACK 不持久化；进程退出后 acknowledged 丢失。
- 不实现 JournaledDispatchGate；ACK 不授予发送资格。
- 不实现 Writer Thread、bounded queue、Recovery、RecoveryCertificate。
- `CloseUnknown` P2 沿用 C1/C2-B；不宣称绝对无泄漏。
- 真实掉电/真实 FlushFileBuffers 故障未验证。
- 旧 ACK 的边界真实性不做完整历史证明；只返回 Stale 且不改变前缀。
- TSan 未执行。

## 11. Git 状态

- HEAD 不变；C2-C 源码/测试未提交。
- `git diff --check` 干净；受保护架构文件无 diff。
- 证据：`project03/evidence-local/2026-12-05-m1d-c2c2/`
- 已有 C2-C1 证据作为历史保留，不覆盖。

**C2-C 结论：PASS（具备 C2-C 最终独立验收条件）**。不等于 C2-C 已正式独立验收，也不自动进入 C2-D。
