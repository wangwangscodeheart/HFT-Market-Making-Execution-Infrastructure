# M1D Phase C C1 Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做只读审查、独立测试重跑和本报告；未修改生产源码、测试、CMake、历史证据、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger 无 tracked diff。
- C1-A/B/C 文档、C1-B 最终验收、C1-C 报告和证据均存在。

## 2. 完整架构路径复核

从源码追踪：

`validate_journal_file_header -> encode_journal_file_header -> CreateFileW -> HandleOwner -> new JournalFile -> write_bytes -> FlushFileBuffers -> Ready -> close`

结论：

1. `journal_file_win.cpp:31-32` 严格使用 `CREATE_NEW`、`GENERIC_WRITE`、`dwShareMode=0`。
2. 不存在 `OPEN_EXISTING`、append、truncate、reopen 或 repair 路径。
3. `journal_file_win.cpp:163-172` 先验证 Header，再用唯一正式编码器 `encode_journal_file_header` 生成 192B。
4. `journal_file_win.cpp:136-159` 处理短写、零进展、WriteFile 失败和越界回报。
5. `journal_file_win.cpp:199-213` 只有完整写入且 Flush 成功后才进入 `Ready`。
6. `journal_file_win.cpp:76-93`、`:185`、`:192`、`:194-195`：CreateFileW 成功后立即有 `HandleOwner`；`new JournalFile` 分配失败时守卫关闭 HANDLE，返回 `AllocationFailure`，不返回 Ready 对象。
7. `journal_file_win.cpp:230-258`：close 成功、CloseFailed、CloseUnknown 三种终态明确；后两者不重试原始 HANDLE。
8. 析构 `noexcept`；初始化失败保留残留文件，不自动删除/覆盖/截断。
9. 未发现错误路径伪造 Ready 或 durable 状态。

## 3. C1-C 进程退出证据复核

Child probe 链接生产 `p03_persistence`，通过 `JournalFileOptions::io` 包装真实 Win32 I/O；父进程通过独立 phase 文件与 `TerminateProcess(0xC1C0)` 握手。

### 3.1 四类退出

1. **创建后退出**：`child_probe` 在 `CreateFileW` 成功后发布 `created`；父进程验证文件 0B，正式解码返回 `Truncated`；再次 CREATE_NEW 返回 `FileAlreadyExists`。
2. **部分 Header 后退出**：真实 `WriteFile` 写入 64B 后发布 `partial:64`；父进程验证 64B 与正式 Header 编码前缀逐字节一致，解码 `Truncated`。
3. **完整 Header、Flush 前退出**：真实 `WriteFile` 完整写入 192B 后在 `write` 返回前发布 `header_written` 并阻塞；父进程验证 192B、正式 Header、identity/epoch/limits/CRC；没有 Flush 证据。
4. **Flush 成功后退出**：真实 `FlushFileBuffers` 成功返回后才发布 `flushed`；父进程验证 192B、正式解码正确；仅证明同步调用成功和进程退出后可读回，不证明真实掉电安全。

### 3.2 阶段握手防误判

- phase 发布顺序与目标操作一致：create、64B write、192B write、Flush 成功分别在对应操作之后发布。
- 每个测试使用独立 `TempDir` 和独立 journal/phase 路径；无旧 phase 误判。
- 父进程轮询 phase 的同时检查子进程是否提前退出；子进程异常退出不会被当作阶段成功。
- 10 秒超时；超时或失败路径调用 `TerminateProcess`、Wait、GetExitCode，并关闭进程/线程句柄。
- 父进程验证退出码为 `0xC1C0`，测试后检查无残留 child 进程。
- child probe 在发布 phase 后只执行 `Sleep(INFINITE)`；phase 之后的 ASan 活跃代码路径不存在。ASan 全量运行 stderr 0、无 sanitizer marker；若 child 在 phase 前崩溃，父进程会因 phase 未出现而失败。
- 文件长度、完整字节、CRC/正式解码、同路径拒绝均有精确断言。

未发现握手虚假阳性或旧 phase 污染证据。

## 4. 独立验证结果

| 验证 | 结果 |
|---|---|
| Debug 全量 CTest | **434/434**；p03_tests 433 cases / 0 failed / 94,587 assertions |
| Release 全量 CTest | **434/434**；同 aggregate |
| MSVC ASan 全量 CTest | **434/434**；exit 0；32.42s；stderr 0 字节；无 ASan marker |
| C1-C 四项 | **4/4**（Debug/Release/ASan） |
| C1-B + C1-C | **32/32**（Debug/ASan 专项；Release 全量包含） |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Phase B/C0 | **32/32** |

ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 runtime、Debug CRT、UCRT；未永久修改系统 PATH。TSan 未执行；C1 无线程，ASan 不能替代 TSan。

## 5. 证据与 SHA256

- C1-C 自身清单：`project03/evidence-local/2026-12-05-m1d-c1c/checksums.sha256`，26/26 当前校验通过。
- R4 历史清单：41 项中 39 项当前仍匹配；`project03/CMakeLists.txt` 与 `project03/tests/journal_file_tests.cpp` 因 C1-C 授权的 test target/child tests 增量而变化。这是版本推进，不是历史证据被篡改；R4 清单保留原快照，未修改。
- 本轮 final acceptance 清单：`project03/evidence-local/2026-12-05-m1d-c1-final-acceptance/checksums.sha256`，覆盖当前源码/测试/CMake、C1-C 报告、Debug/Release/ASan 日志与退出码。
- 原始日志未修改；本轮新日志独立目录保存。

## 6. 风险分级

### P0

无。

### P1

无。

### P2

1. **`CloseUnknown` 可能放弃尚未释放的 HANDLE。** 若 seam 在底层 close 前抛异常，调用方无法区分“未执行”和“已执行但结果未知”。当前置空 HANDLE、进入 `CloseUnknown`、不重试，以避免关闭被 OS 复用的 HANDLE。真实 `Win32JournalFileIo::close` 不抛异常；风险主要存在于自定义/测试 seam。该策略是保守选择，不是所有异常路径绝对无泄漏。
2. **`create_new` 后抛异常的 seam 契约依赖实现方。** 生产代码无法发现未知 HANDLE；`journal_file.hpp:33-35` 已要求实现方在抛出前关闭。真实 Win32 实现不抛异常，测试 seam 遵守并有真实打开探针。
3. **公开 `JournalFileOptions::io` 测试 seam。** 默认 null，不隐式进入生产；建议后续阶段明确测试专用边界。

### P3

1. R4 历史清单中两个源代码条目因 C1-C 增量而不再匹配当前文件；这是授权版本推进，不应修改历史清单。
2. Child probe 不单独解析 child stderr；当前 ASan 全量运行 stderr 为空。若未来 child 在 phase 后增加实际代码，应增加 stderr 捕获。
3. 未验证真实掉电、进程崩溃后的恢复、真实磁盘介质故障。
4. 未执行 TSan。
5. `M1D_PHASE_C_ARCHITECTURE.md:34` 仍有旧链接描述。

## 7. 最终回答

1. C1-A 设计是否被正确实现：**是**；C1-B/C 实现与设计一致，偏差已记录。
2. C1-B 异常安全是否成立：**是**；R1/R2/R3 修复与回归成立，`CloseUnknown` 为已记录 P2。
3. C1-C 四类退出证据是否可信：**是**；真实 Windows I/O、精确字节断言和正式解码器均成立。
4. 阶段握手是否具有足够防误判能力：**是**；独立路径、操作后发布、进程退出检查、超时清理和退出码校验均存在。
5. 是否存在剩余 P0/P1：**无**。
6. 已知 P2 是否可接受：**可接受**；不阻断 C1 验收，不宣传为绝对无泄漏。
7. C1 是否整体满足批准的工程契约：**是**。
8. 是否允许 C1 正式封板：**允许**。
9. 是否建议进入 C2 审批：**建议申请 C2 审批**；本轮不自动进入 C2。

**PASS**
