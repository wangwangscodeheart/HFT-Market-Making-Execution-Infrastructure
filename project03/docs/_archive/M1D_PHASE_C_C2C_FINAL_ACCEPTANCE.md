# M1D Phase C C2-C Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做只读审查、必要测试重跑和本报告；未修改源码、测试、CMake、历史报告或证据，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无 tracked diff。
- C2-C2 SHA256 清单 26/26 通过。

## 2. ACK 状态机复核

`journal_writer.cpp:110-132` 的 `acknowledge`：

1. journal identity；
2. WriterEpoch；
3. batch / durable seq 非零；
4. `last_durable` 存在；
5. 超过 durable → FutureBoundary；
6. batch 等于最新 durable 但 seq 不匹配 → InvalidBoundary；
7. batch 更旧且 seq 合法 → Stale；
8. 当前 `last_durable` 精确重复 → Duplicate；
9. 当前最新 durable boundary → Accepted，只推进 acknowledged。

不变量：

```text
0 <= acknowledged <= durable <= written <= produced
```

源码确认：

- sync 成功不会自动推进 acknowledged。
- ACK 不修改 durable/written/produced。
- ACK 不改变 Writer state/fault。
- ACK 不调用 append/sync、WriteFile、FlushFileBuffers。
- ACK 不持久化、不生成 Journal 记录、不授予发送资格。
- ACK 参数复用 `JournalDurabilityAcknowledgement`，无第二套 token。

## 3. Identity / Epoch / Boundary

- `ack.writer.journal != config_.writer.journal` → WrongIdentity。
- `ack.writer.writer_epoch != config_.writer.writer_epoch` → WrongEpoch。
- 两项均在 stale/duplicate 之前检查。
- batch/seq 为 0 → InvalidBoundary。
- future/超过 durable → FutureBoundary。
- batch 等于最新 durable 但 seq 不匹配 → InvalidBoundary。
- 错误 identity/epoch + 旧 boundary 不会被当作合法旧 ACK。

## 4. Stale / Duplicate 真实性

**Duplicate：**

- 精确比较 `last_acknowledged_` 与当前 `last_durable_` 的 batch 和 last sequence。
- 不只看 sequence；batch 不同不会误判 Duplicate。
- 重复 ACK 不推进、不 I/O。

**Stale：**

- 在 identity/epoch 校验之后，batch 更旧且 seq 不超过当前 durable 时返回 Stale。
- 当前实现只保留 `last_durable` 与 `last_acknowledged`，不保存完整历史 Batch 索引，因此 **不能证明任意旧 boundary 曾经真实存在**。
- Stale 仅是无副作用分类：不改变 acknowledged/durable/written/produced，不产生 I/O，不是合法确认凭证，也不是历史交易事实验证。
- `JournalAckResult` 使用明确状态枚举，没有把 Stale 暴露为 Accepted 或 bool 成功。

## 5. Poisoned 后 ACK

验证两种 Poisoned：

- **append 失败**：batch2 部分写入失败 → Poisoned，written=1，durable=1；ACK batch1 Accepted，ack=1；ACK batch2 FutureBoundary；append/sync 继续拒绝；sink sync 不增加。
- **sync 失败**：batch2 written=2，durable=1；ACK batch1 Accepted；ACK batch2 FutureBoundary；Writer 仍 Poisoned；再次 sync Poisoned，无额外 sink 调用。

ACK 不会自动修复写入资格、不会 reopen、不会补做 sync、不会把未 durable boundary 升级为可信事实。

## 6. Group Commit ACK

三个连续 Batch 完整写入后一次 sync：

- durable 到 C；
- ACK 前 acknowledged 保持 0；
- ACK C Accepted，ack=C；
- ACK B Stale，ack 不回退；
- 重复 ACK C Duplicate；
- ACK 后无额外 sink sync/write；
- durable/written/produced 不变；
- 只接受最新 durable boundary 的契约保持不变。

## 7. 真实文件零 I/O

`JOURNAL_WRITER_ack_real_file_does_no_io` 使用 `CountingIo` 包装真实 `CreateFileW` / `WriteFile` / `FlushFileBuffers` / `CloseHandle`：

- 真实创建 Journal、写入 Header、写入 Batch、Flush；
- sync 成功后清零 WriteFile/FlushFileBuffers 计数；
- 执行 Owner ACK；
- 计数保持 0；
- JournalFile 仍 Ready；
- 关闭后文件字节与 ACK 前一致，正式 Batch 编码匹配。

计数器接入真实 Windows I/O 路径，不是与文件无关的假计数。该证据证明 ACK 不触发文件 I/O；不证明真实掉电耐久性。

## 8. 异常安全与类型契约

- ACK 无动态分配、无文件操作、无异常路径。
- 错误 ACK 不 Poison Writer、不改变 fault、不改变任何前缀。
- `JournalAckResult` 状态明确；Accepted/Duplicate/Stale 与拒绝状态可区分。
- 不存在绕过 identity/epoch 的公共入口；ACK 不接受调用方提供的内部 boundary 指针。
- CounterExhausted 后 append 拒绝，但已 sync 的最新 durable boundary 仍可 ACK；测试通过。
- Snapshot 的 acknowledged/last_acknowledged 与内部状态一致。

## 9. 独立测试结果

| 验证 | 结果 |
|---|---|
| C2-C 专项 | **50/50** |
| Debug 全量 CTest | **471/471** |
| Debug aggregate | 470 cases / 0 failed / 94,903 assertions |
| Release 全量 CTest | **471/471** |
| Release aggregate | 470 cases / 0 failed / 94,903 assertions |
| MSVC ASan 全量 CTest | **471/471**；exit 0；35.16s；stderr 0 字节；无 ASan marker |
| C1 file-related | **40/40** |
| Phase B/C0 + Writer | **61/61** |
| Worker death | **1/1** |
| Adapter Ingress | **20/20** |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行；C2-C 无线程。

## 10. 风险与边界

### P0

无。

### P1

无。

### P2

1. ACK 不持久化；进程退出后 acknowledged 丢失。它不是 RecoveryCertificate。
2. Stale 不证明历史 boundary 真实性，仅作无副作用忽略；调用方不得把 Stale 当作授权或审计事实。
3. `CloseUnknown` P2 沿用 C1/C2-B；不宣称绝对无泄漏。
4. 真实掉电/真实 FlushFileBuffers 故障未验证。

### P3

1. 未实现 JournaledDispatchGate、发送资格、Writer Thread、bounded queue、Recovery。
2. TSan 未执行。
3. 旧 boundary 无完整历史索引；该限制已明确，不阻断 C2-C。

## 11. 最终回答

1. ACK identity / epoch 校验是否正确：**是**；且在 stale/duplicate 之前。
2. Boundary 校验是否充分：**是**；只接受当前最新 durable boundary。
3. Stale / Duplicate 是否符合契约：**是**；Duplicate 精确匹配，Stale 无副作用且不证明历史事实。
4. Poisoned 后 ACK 是否安全：**是**；仅可 ACK 已冻结 durable boundary，Writer 保持 Poisoned。
5. Group Commit ACK 是否正确：**是**；C Accepted、B Stale、重复 C Duplicate。
6. 真实文件零 I/O 是否可信：**是**；真实 Windows I/O 计数器在 ACK 期间保持 0，文件字节不变。
7. 是否存在 P0/P1：**无**。
8. C2-C 是否具备正式验收条件：**是**。
9. 是否建议批准 C2-D：**建议申请 C2-D 授权**；本轮不自动进入 C2-D。

**PASS**
