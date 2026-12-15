# M1D Phase C C1-B Final Independent Acceptance

日期：2026-12-05（Asia/Tokyo）。本轮只做独立只读源码审查、必要测试重跑和本报告；未修改源码、测试、CMake、既有报告、V1.1 或 ADR，未 commit/push/reset/clean。

## 1. 基线

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- 工作树：C1-B/R1–R4 成果未提交；`.idea/` 未跟踪。
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- ADR001–ADR010：10 个文件，无 tracked diff。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger：无 tracked diff。
- `M1D_PHASE_C_C1B_FINAL_ACCEPTANCE.md` 在审查前不存在。

## 2. R1 P1 修复独立复核

**结论：已修复。**

- `journal_file_win.cpp:31-32`：`CreateFileW` 使用 `GENERIC_WRITE`、`dwShareMode=0`、`CREATE_NEW`。
- `journal_file_win.cpp:76-93`：`HandleOwner` 是局部 RAII 守卫，构造 `noexcept`。
- `journal_file_win.cpp:185`：seam 返回 HANDLE 后立即建立守卫，守卫接管前没有会抛异常的操作。
- `journal_file_win.cpp:192`：`owner.release()` 在成功构造 `JournalFile` 时只转移一次。
- `journal_file_win.cpp:194-195`：`new JournalFile` 抛 `bad_alloc` 时守卫析构关闭 HANDLE，返回 `AllocationFailure`，不返回 Ready 对象。
- 残留文件不被删除；R1 真实测试验证同路径 `CREATE_NEW` 仍返回 `FileAlreadyExists`。
- 未发现其他裸 HANDLE 所有权窗口；`Win32JournalFileIo::create_new` 正常返回后由 `JournalFile`/守卫持有。

## 3. R2 关闭状态机独立复核

**结论：成立。**

- `journal_file_win.cpp:230-258`：
  - close 成功：`handle_=nullptr`，`Closed`。
  - `CloseHandle` 返回失败：`handle_=nullptr`，`CloseFailed`，保留 OS 错误。
  - seam 抛异常：`handle_=nullptr`，`CloseUnknown`，不重试原始 HANDLE。
  - `CloseFailed`/`CloseUnknown` 是终止状态，重复 close 不调用底层关闭。
- 析构 `noexcept`；仅在 `handle_` 非空时尝试关闭，并吞掉异常。
- 未发现关闭后继续使用 HANDLE、重复 CloseHandle 或把未知关闭报告为成功的路径。
- R2 测试覆盖 close 前/后抛异常、`bad_alloc`、CloseHandle 失败、显式 close 后析构、重复 close。
- `CloseUnknown` 的剩余风险见第 7 节，不构成 P1。

## 4. R3 真实文件证据独立复核

**结论：可信。**

- 独占：`JOURNAL_FILE_exclusive_share_mode_rejects_open_existing` 在第一个句柄保持打开时，用 `OPEN_EXISTING` 第二次打开，实际得到 `ERROR_SHARING_VIOLATION`；不是第二次 `CREATE_NEW` 失败。
- 原 JournalFile 仍 Ready；文件长度和内容不变；关闭后可正常只读打开。
- Partial：`JOURNAL_FILE_seam_write_throws_after_partial_preserves_prefix` 通过真实 `WriteFile` 写入 64B，再注入失败；残留文件长度 64B，内容逐字节等于 Header 编码前缀，未 Ready，同路径 `CREATE_NEW` 拒绝。
- Seam：create 前/后、write 前/部分写入后、flush 前/后、close 前/后、`bad_alloc` 均有具体错误、stage、Ready 状态、文件长度和底层调用次数断言。
- create 后抛异常测试用真实共享打开探针证明 HANDLE 已释放，不只依赖 close 计数。
- fake close 的调用次数只证明调用次数，不冒充真实资源释放；`CloseUnknown` 释放结果明确标为未知。

## 5. 验证矩阵

| 验证 | 结果 |
|---|---|
| Debug 全量 CTest | **430/430**；p03_tests 429 cases / 0 failed / 94,544 assertions |
| Release 全量 CTest | **430/430**；同 aggregate |
| MSVC ASan 全量 CTest | **430/430**；exit 0；30.72s；stderr 0 字节；无 ASan marker |
| C1-B 专项 | **28/28** |
| M1C Worker death | **1/1** |
| Adapter Ingress | **20/20** |
| Phase B/C0 | **32/32** |
| R4 SHA256 清单 | 41 项全部匹配；清单 SHA256 `6f5c02a29138b05dea55bc2d67a11ed1d7ee477d847e91ff821d9e046290ecee` |

证据：

- `project03/evidence-local/2026-12-05-m1d-c1b-final-accept-debug-01/`
- `project03/evidence-local/2026-12-05-m1d-c1b-final-accept-release-01/`
- `project03/evidence-local/2026-12-05-m1d-c1b-final-accept-asan-01/`
- 本轮验收 SHA256 清单：`project03/evidence-local/2026-12-05-m1d-c1b-final-acceptance/checksums.sha256`
- ASan 使用当前进程临时 PATH 加载 MSVC 14.44.35207 x64 ASan runtime、Debug CRT 和 UCRT；未永久修改系统 PATH。

TSan 未执行；C1-B 无线程，ASan 不能替代 TSan。

## 6. 架构与格式契约

- `CREATE_NEW`，不覆盖、不截断、不追加。
- `dwShareMode=0`，真实 `OPEN_EXISTING` 共享冲突已验证。
- Header 使用唯一正式编码器；192B 完整写入后才 Flush；Flush 成功后才 Ready。
- 初始化失败保留残留文件；不自动 reopen/repair/truncate/delete。
- 未实现 Batch Commit、durable/acknowledged、Writer Thread、bounded queue、Recovery、RecoveryCertificate、JournaledDispatchGate、发送资格或 Core 接入。
- 不宣称完整 WAL、掉电持久化或崩溃恢复。

## 7. 风险分类

### P0

无。

### P1

无。

### P2

1. **`CloseUnknown` 可能保留未关闭 HANDLE。** 若 seam 在底层 close 前抛异常，调用方无法区分“未执行”和“已执行但结果未知”。当前置空 HANDLE、进入 `CloseUnknown`、不重试，以避免关闭被 OS 复用的 HANDLE。真实 `Win32JournalFileIo::close` 不抛异常，因此这一风险主要存在于自定义/测试 seam。该策略是保守选择，不应宣称为绝对无泄漏；C1-B 可接受，C1-C 可继续评估契约。
2. **`create_new` 后抛异常的 seam 契约依赖实现方。** 生产代码无法发现未知 HANDLE；`journal_file.hpp:33-35` 已要求实现方在抛出前关闭。真实 Win32 实现不抛异常，测试 seam 遵守契约并有真实打开探针。
3. **`JournalFileOptions::io` 是公开测试注入 seam。** 默认 null，不会隐式进入生产；生产调用方仍可显式注入。建议后续阶段明确测试专用边界。

### P3

1. 对 `Closed`/`CloseUnknown` 调用 `write_all`/`sync` 会返回 `Poisoned` 并把状态转为 `Failed`，不误用 HANDLE，也不进入 Ready；属于状态表达细节。
2. `M1D_PHASE_C_ARCHITECTURE.md:34` 仍有过时的 `p03_persistence` 链接描述。
3. 未验证真实掉电、进程崩溃、真实磁盘故障；不属于 C1-B。
4. TSan 未执行；C1-B 无线程。

## 8. 最终回答

1. R1 P1 是否确实修复：**是**。
2. R2 关闭语义是否成立：**是**；`CloseFailed`/`CloseUnknown` 终止且不重复关闭。
3. R3 真实文件证据是否可信：**是**；独占、partial、seam 分支均实际命中。
4. R4 全量验证是否真实通过：**是**；本轮独立重跑 Debug/Release/ASan 均 430/430。
5. 是否仍存在 P0/P1：**无**。
6. CloseUnknown 剩余风险是否可接受：**可接受（P2）**，前提是明确它不是绝对无泄漏保证。
7. 是否满足 C1-A 批准的实现契约：**是**；C1-B 范围外功能未提前实现。
8. C1-B 是否正式具备验收条件：**是**。
9. 是否建议批准 C1-C：**建议在用户另行授权后进入 C1-C**；本轮不授权、不实施。

**PASS**
