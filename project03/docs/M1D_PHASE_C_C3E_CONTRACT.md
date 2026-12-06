# M1D Phase C C3-E Contract: Comprehensive Fault Acceptance Design

日期：2026-12-06（Asia/Tokyo）。C3-E1 仅设计，不改生产源码/测试/CMake，不进入 C3-E2 实现，不实现 Recovery/Dispatch Gate。基线：`main`，HEAD = `origin/main` = `e8da077bfad0d4d5fcbaab2539f529e33a76c874`；C3-D 已正式封板（P1-1 独立复验 PASS，源码清单 `ef078714…32f20`）。

## 1. 事实边界（不得混淆）

- 进程内 Owner ACK = 对**已发布** durable boundary 的确认；不是持久化证书，不授权发送。
- 已发布 Durable Snapshot / `snapshot_version` = 进程内累计观察状态；不是 RecoveryCertificate。
- Worker Faulted/Stopped = 生命周期状态；不等于恢复点。
- 唯一跨进程可观察的持久化事实 = Journal 文件可解码前缀（header + 完整 batch）。ACK、durable snapshot、队列内容、admitted 未写项均**不持久化**，崩溃即丢失。
- V1.1/ADR006 约束不变：`ack≤durable≤written≤produced`；ACK 不证明崩溃前已 fsync；无 M1 同步绕过。

## 2. 综合故障矩阵（现状：Covered / Gap / Out-of-scope）

### A. Admission / Queue / 预算
| 故障 | 现状 | 处置 |
|---|---|---|
| QueueFull / capacity / wire / memory 预算拒绝且不消耗 sequence | Covered（`JOURNAL_ADMISSION_*`16 用例） | E2 只补 worker 并发下的预算不变式 |
| close / close-first / close×admit latch / 已接受可 drain | Covered | — |
| Wrong writer / sequence gap → Poisoned，不发布 boundary | Covered | — |
| CounterExhausted / double/forged complete / 多 in-flight 乱序 | Covered（admission 层） | worker 层单 in-flight、uint64 max，不可注入（源码/类型证据） |
| QueueFull 后 worker 阻塞→释放→drain | **Gap** | E2 确定性（Gate + block flush） |
| admit/take/complete 并发下 queued/in-flight 双预算 | **Partial** | E2 快照预算不变式 |

### B. Worker append / write
| 故障 | 现状 | 处置 |
|---|---|---|
| write error（`fail_batch_write`）→ fail-closed | Covered | — |
| write 抛 `bad_alloc` → fail-closed | Covered | — |
| 部分写 / 短写 / 零进度（worker 层） | C1/C2 覆盖；**worker 层 Gap** | E2 加测试 FakeIo 短写/零进度 |
| encode 分配失败 | 不可注入 | 类型/源码证据（无 throwing allocator seam），限制记录 |
| append 非法 boundary | 公开 API 下 admission 先拒 | Out-of-scope（不可达） |

### C. Sync / final sync
| 故障 | 现状 | 处置 |
|---|---|---|
| flush error → 不发布 durable | Covered | — |
| sync 抛异常 / `bad_alloc` | C2 覆盖；**worker 层 Gap** | E2 加 throw-flush seam |
| final sync 失败 | 逐批 sync 使 durable==written → no-op；仅 ready 失败可致，但先于其会已 fault | 源码论证不可达；E2 记录限制 |
| final sync no-op 不额外 Flush | Covered | — |

### D. Durable 发布 / Snapshot / ACK
| 故障 | 现状 | 处置 |
|---|---|---|
| append 只推进 written；sync 才推进 durable | Covered | — |
| Publish prepare OOM（P1-1）原子性 | Covered（`p1_*` 6 用例） | — |
| 复合 Snapshot 一致 / 并发读者不变量 | Covered（`d3_snapshot_invariants`） | — |
| sync 成功未发布窗口 ACK=Future/NotDurable | Covered | — |
| ACK 全分类 + 与 C2 差分 + 零真实 Win32 I/O | Covered（`d2/d3`） | — |
| ACK vs Fault/Stop 并发 | Covered | E2 补 Fault+stop_for |

### E. Fault / Stop / 生命周期
| 故障 | 现状 | 处置 |
|---|---|---|
| append/sync/per-item/outer/completion/final 六类 fault 出口 close-first | Covered | — |
| CloseFailed / CloseUnknown / 重复 close | Covered（worker + C1） | — |
| stop 空/重复/after fault | Covered | E2 补 fault 后队列残留与重复 stop |
| stop_for 超时后 join | Covered | E2 补 worker 阻塞 sync 时 stop/stop_for |
| 未观察 write/outer exception fail-stop | Covered（death 3 场景 42+marker） | — |
| 未观察 `bad_alloc`/sync exception child | **Partial** | E2 可选补 child 证据 |
| self-join（hook 误用） | 未防护 | 测试设计禁止；P2 记录 |

### F. 崩溃 / 重启
| 故障 | 现状 | 处置 |
|---|---|---|
| C2 顺序 Writer 崩溃窗口 D1–D7（9 用例） | Covered（`JOURNAL_C2D_*`） | — |
| C1 文件创建/半头/半记录崩溃 | Covered（`JOURNAL_FILE_CHILD_*`） | — |
| Async Worker 崩溃：半记录/整批未 sync/sync 后未发布/发布后未 ACK/队列残留 | **Gap** | **E3**（child crash + 现有 decoder 只读扫描） |
| 重启后 durable/ACK 不可从内存恢复 | **Gap（契约确认）** | E3 断言仅文件前缀为事实，无 RecoveryCertificate |

### G. 真实 Win32 I/O
| 故障 | 现状 | 处置 |
|---|---|---|
| 真实 Create/Write/Flush/Close + ACK 零 I/O 计数 | Covered（`Win32CountingIo`） | — |
| 真实 Win32 Write/Flush/Close 失败注入 | **Gap**（生产 Win32 io 匿名；故障仅 FakeIo） | E2 新增 test-only `Win32FaultIo`（真实调用+定点失败） |
| 磁盘满 / 设备错误 / torn sector / 掉电 | 不可在进程内验证 | Out-of-scope；E3 仅进程崩溃，不代表掉电 |

## 3. 现有测试基础（已通过，不重复实现）

- Admission 专项 16（叠加 worker admission 交互后名称过滤 24）、Worker 41 + death 1 = 42（含 D2/D3/P1-1）、Queue 7、Wake 3、C2 commit/sink/ACK/crash 44（SINK 8、ACK 11、C2D 9）、C1 file 32（与 FileSink 合计 file-related 40）、Ingress/Adapter 47、Worker death 1（3 场景）。
- 已有确定性手段：`FakeIo`（定点 write/flush 失败/阻塞/抛异常）、`Gate`/latch、`before_take/after_take/fault_hook`、`before_durable_publish_hook`、`publish_prepare_hook`、真实 `Win32CountingIo`、child death/crash probe、C2 差分 sink。
- 结论：A–E 的正常与主要故障已完成；C3-E 不重测 C3-D，只补 **Gap 窗口**、**崩溃可观察事实**、**真实 Win32 失败注入**与**最终全量证据**。

## 4. C3-E2：进程内故障矩阵闭合

- **输入契约**：封板 C3-D 源码（manifest `ef078714…32f20`）、本契约、现有 seam；不改 C2/C3-D 语义。
- **允许修改**：`tests/journal_worker_tests.cpp`、`tests/journal_worker_death_probe.cpp`/`death_test.cpp`（可选）、新增 test-only `Win32FaultIo`（测试文件内）、`journal_worker.hpp/.cpp` 仅限默认空的最小 seam、CMake 测试注册。禁止改 C2/Admission/JournalFile/Core/Gate/OMS/Risk/Funds。
- **故障矩阵**：QueueFull 后 worker 阻塞→释放→drain；双预算快照不变式；worker 层短写/零进度/写异常；flush 抛异常/`bad_alloc`；worker 阻塞 sync 时 stop/stop_for（deadline + release）；fault+stop_for；fault 后队列残留（`queued_batches/in_flight` 可审计、有界、无虚假 written/durable）；重复 stop；ACK 在这些窗口的分类；完整 Boundary/version 一致；真实 Win32 write/flush/close 定点失败。
- **确定性方案**：Gate/blocking FakeIo/Win32FaultIo；无 sleep；注入点精确；断言 `snapshot()` 全字段 + `last_*` + `ack` + admission closed/no-hole + `snapshot_version` 增量。
- **验收门槛**：新增专项全绿；Debug 全量 CTest + 新用例 ASan 子集；无 P0/P1；红线（虚假 durable、ACK 越界、Faulted 后成功 admit、UAF/double complete、原始异常丢失）为零。
- **阻断项**：任一红线出现立即停止并报告，不扩范围。
- **停止条件**：证据 + 精简报告后暂停，等待 E3 授权。

## 5. C3-E3：崩溃窗口与重启可观察事实

- **输入契约**：E2 PASS；复用 C2-D/C1 child crash 模式与现有 `decode_journal_batch`（只读测试辅助，非 Recovery Scanner）。
- **允许修改**：新增 test-only crash probe 可执行 + 测试 + CMake；不改生产源码。
- **故障矩阵**：child 在 header 后、半记录/半尾、整批写完未 sync、sync 后未发布、发布后未 ACK、存在 admitted 队列残留时 `_Exit`；重启独占打开与文件前缀扫描；验证 durable/written 只能由文件前缀推断，内存 ACK/durable/队列不恢复。
- **确定性方案**：受控 child 退出点 + 父进程解码；对每个窗口断言可读前缀与“无超额 durable/ACK 声明”。
- **验收门槛**：所有窗口无“文件声明超过已 fsync 事实”；无 RecoveryCertificate/发送资格；in-memory 丢失明确记录。
- **阻断项**：崩溃后出现虚假 durable 证据、越界读取或 ACK 重建 → 停止。
- **停止条件**：证据 + 报告后暂停。

## 6. C3-E4：最终综合验收与资源边界

- **输入契约**：E2+E3 PASS。
- **允许修改**：测试/文档/脚本；不改生产源码（除 P0/P1 需单独授权）。
- **故障矩阵/压力**：capacity/wire/memory 上限；长跑 admit→process→stop 有界；QueueFull/阻塞/恢复；fault/stop 交错；全量回归 C1/C2/C3、death、Ingress。
- **验收门槛**：Debug/Release/MSVC ASan 全量 CTest 通过；/W4 /WX；TSan 可用则跑，否则如实记录；SHA256 证据；P0/P1 为零；P2 记录。
- **阻断项**：Release/ASan 失败或任一 P0/P1。
- **停止条件**：C3-E 最终报告后暂停，等待封板授权；不自动进入 Recovery/Dispatch。

## 7. 既有 P2 评估（不擅自修复）

1. **stop_for 超时后析构可能等待 OS I/O**：真实永久阻塞不可在进程内解除。E2 用可控阻塞 seam + `release` 验证“超时→重试 stop→join”；真实 OS 挂起列为限制，不以此判失败。若要求“析构有界”需独立取消机制授权。
2. **无 self-join guard**：E2 测试与 seam 明确禁止在 worker 线程调用 `stop`；正常 Owner 路径不受影响。修复需独立授权（建议后续以线程 id guard 评估）。
3. **测试 seam 位于生产 config**：所有 hook 默认空、`if(hook)` 守卫，语义不变。E2 新增 seam 同样默认空；C3-E4 汇总 seam 清单。是否用 `P03_TESTING` 编译期隔离属可选加固，需授权。

## 8. 风险分级与 C3-E2 前置条件

- **P0/P1（当前）**：无。
- **P2**：上述 stop_for 阻塞、self-join、生产 config seam；`Win32FaultIo` 仍不能模拟磁盘满/掉电；TSan 未执行。
- **P3**：snapshot_version 非持久化证书；ACK 规则与 C2 重复；encode OOM/FinalSync 失败/CounterExhausted(worker) 不可注入，仅源码/类型证据。
- **C3-E2 前置条件**：**已具备**（C3-D 封板、P1-1 独立 PASS、seam 默认空、矩阵与现有测试基线明确）。唯一附加约束：E2 必须显式回避/记录 stop_for 真实 OS 阻塞与 self-join seam 误用，且新增 seam/`Win32FaultIo` 仅限测试、默认空。

**结论：C3-E 可拆为 E2（进程内故障闭合）、E3（崩溃/重启可观察事实）、E4（最终全量与资源边界）。当前具备实施 C3-E2 的前置条件；本轮不进入 E2，不实现 Recovery/Dispatch Gate。**
