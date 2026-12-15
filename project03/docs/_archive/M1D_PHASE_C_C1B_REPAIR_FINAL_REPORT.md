# M1D Phase C C1-B Repair Final Report

日期：2026-12-05（Asia/Tokyo）。本报告只做 R4 全量验证、源码差异核查与验收准备；未进入 C1-C/C2/C3/C4，未 commit/push/reset/clean。

## 1. Git 基线与状态

- 仓库：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：同一 commit
- 未提交/未跟踪成果：C1-B/R1/R2/R3/R4 源码、测试、报告和证据。
- V1.1 SHA256：`95EDF48D1F16BF088F3C214AFD2D9779CC42C72C0EC6A50699BA9BAE4207E2AF`，匹配。
- CoreLoop、LocalDispatchGate、OMS、RiskEngine、FundsLedger、V1.1、ADR001–ADR010 无 tracked diff。
- `git diff --check` 无输出。

## 2. 真实修改文件

修改：

- `project03/CMakeLists.txt`
- `project03/include/p03/journal_format.hpp`
- `project03/src/journal_format.cpp`

新增：

- `project03/include/p03/journal_file.hpp`
- `project03/src/journal_file_win.cpp`
- `project03/tests/journal_file_tests.cpp`
- `project03/docs/M1D_PHASE_C_C1B_REPORT.md`
- `project03/docs/M1D_PHASE_C_C1B_REPAIR_FINAL_REPORT.md`

未修改既有格式编码字节；`encode_journal_file_header` 仅复用新增的 Header 校验。

## 3. 最终所有权模型

### 3.1 创建阶段

- `journal_file_win.cpp:31-32`：`CreateFileW`，`GENERIC_WRITE`、`dwShareMode=0`、`CREATE_NEW`、`FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH`。
- `journal_file_win.cpp:76-93`：本地 `HandleOwner` 守卫。
- `journal_file_win.cpp:185`：`CreateFileW` seam 返回后立即由守卫接管 HANDLE。
- `journal_file_win.cpp:192`：成功构造时 `owner.release()` 只转移一次。
- `journal_file_win.cpp:194-195`：`new JournalFile` 抛 `bad_alloc` 时守卫关闭 HANDLE，返回 `AllocationFailure`，不返回 Ready 对象，不删除残留文件。

### 3.2 写入与 Flush

- `journal_file_win.cpp:199-213`：Header 完整写入后 `HeaderWritten`，Flush 成功后 `HeaderSynced`，最终 `Ready`。
- `journal_file_win.cpp:136-159`：短写继续、零进展有界、写失败/越界回报 fail-closed。
- Flush 失败返回 `SyncFailed`，不进入 Ready。

### 3.3 Close

- `journal_file_win.cpp:230-258`：
  - 成功：`handle_=nullptr`，state `Closed`。
  - `CloseHandle` 返回失败：`handle_=nullptr`，state `CloseFailed`，保留 OS 错误。
  - seam 抛异常：`handle_=nullptr`，state `CloseUnknown`，不重试原始 HANDLE。
  - `CloseFailed`/`CloseUnknown` 都是终止状态；重复 close 不调用底层关闭。
- 析构 `noexcept`；仅在 `handle_` 非空时尝试关闭并吞掉异常，避免二次异常终止。
- `journal_file.hpp:33-35` 明确 `create_new` seam 契约：返回已拥有 HANDLE，或在抛异常前关闭已创建 HANDLE。

## 4. R1/R2/R3 摘要

- **R1**：修复 `CreateFileW` 成功后 `new JournalFile` 抛 `bad_alloc` 的 HANDLE 泄漏。红灯测试在旧代码上 `bad allocation`；修复后测试通过，残留文件保留、同路径 CREATE_NEW 拒绝、句柄关闭一次。
- **R2**：修复 close 抛异常后的重复关闭。新增 `CloseUnknown`；未知结果不重试；`CloseFailed` 也不重复关闭；析构不传播异常。红灯测试旧代码 close 次数 2，修复后 1。
- **R3**：真实 Windows 独占、seam 异常、真实 partial Header 残留下通过。第二次 `OPEN_EXISTING` 返回 `ERROR_SHARING_VIOLATION`；64B 真实写入后注入失败，残留 64B 前缀，未 Ready，同路径 CREATE_NEW 拒绝。

## 5. R4 全量验证

### 5.1 Debug

- 全量 CTest：**430/430**。
- `p03_tests`：429 cases / 0 failed / 94,544 assertions。
- 证据：`project03/evidence-local/2026-12-05-m1d-c1b-repair-r4-debug-01/`。

### 5.2 Release

- 全量 CTest：**430/430**。
- `p03_tests`：429 cases / 0 failed / 94,544 assertions。
- 证据：`project03/evidence-local/2026-12-05-m1d-c1b-repair-r4-release-01/`。

### 5.3 MSVC ASan

- 全量 CTest：**430/430**。
- 退出码 0；耗时 32.02 秒；stderr 0 字节；无 AddressSanitizer 报告 marker。
- ASan 使用当前进程临时 PATH：MSVC 14.44.35207 x64 ASan runtime、Debug CRT、UCRT；未永久修改系统 PATH。
- 证据：`project03/evidence-local/2026-12-05-m1d-c1b-repair-r4-asan-01/`。

### 5.4 专项

Debug 与 ASan 均通过：

- C1-B：**28/28**
- M1C Worker death：**1/1**
- Adapter Ingress：**20/20**
- Phase B/C0：**32/32**

R1 分配失败、R2 close 异常/重复关闭、R3 独占/seam/partial 测试均包含在 C1-B 28 项中并通过。

## 6. R3 证据真实性复核

- 独占测试实际使用第二个 `OPEN_EXISTING`，捕获 `ERROR_SHARING_VIOLATION`，不是第二次 `CREATE_NEW` 失败。
- Partial 测试实际通过 `WriteFile` 写入 64B，文件长度为 64B，内容逐字节等于 Header 编码前缀。
- Seam 异常测试检查具体错误、stage、Ready 状态、文件长度、底层 write/flush/close 次数。
- create 后抛异常测试通过共享打开探针证明 HANDLE 已释放，不只依赖 close 计数。
- fake close 测试的 close 次数只证明调用次数，不冒充真实资源释放；`CloseUnknown` 的资源释放结果明确标记为未知。

## 7. 缺陷与风险分类

### P0

无。

### P1

无。

### P2

1. **`CloseUnknown` 可能保留未关闭 HANDLE。** 若 seam 在实际关闭前抛异常，调用方无法区分“未执行”和“已执行但结果未知”。当前策略置空 HANDLE、进入 `CloseUnknown`、不重试，以避免误关闭被 OS 复用的 HANDLE。这是保守选择；真实 `Win32JournalFileIo::close` 不抛异常，风险主要存在于自定义/测试 seam。C1-B 内不调整契约，C1-C 可继续评估。
2. **`create_new` 后抛异常的 seam 契约依赖实现方。** 生产代码无法发现未知 HANDLE；`journal_file.hpp` 已要求实现方在抛出前关闭，真实 Win32 实现不抛异常，测试 seam 遵守并有真实打开探针。
3. **`JournalFileOptions::io` 是公开注入 seam。** 默认 null，不会隐式进入生产；但生产调用方仍可显式注入。建议后续阶段明确测试专用边界。
4. **CloseUnknown 下的后续 write_all/sync 会返回 Poisoned，但状态会转为 Failed。** 不误用 HANDLE，也不进入 Ready；属于状态表达细节，非阻断。

### P3

1. C1-A 设计中的 `unique_ptr` 注入实现为 `shared_ptr`，`JournalFileIo::create_new` 返回 `JournalIoCreate`；已在 C1-B 报告记录。
2. `M1D_PHASE_C_ARCHITECTURE.md:34` 仍有过时的链接描述，建议文档同步。
3. 未验证真实掉电、进程崩溃、真实磁盘 I/O 错误；这些不属于 C1-B。
4. TSan 未执行；C1-B 无线程，ASan 不能替代 TSan。

## 8. SHA256 与证据

- R4 证据汇总：`project03/evidence-local/2026-12-05-m1d-c1b-repair-r4/`
- 校验清单：`project03/evidence-local/2026-12-05-m1d-c1b-repair-r4/checksums.sha256`
- 清单覆盖本报告、C1-B 实施报告、源码/测试/CMake、Debug/Release/ASan 关键日志与退出码。
- 原始日志未修改；R4 新证据独立目录保存。

## 9. 结论

- 真实 Windows 独占语义：**已验证**。
- seam 异常：**已充分覆盖本阶段约定的 create/write/flush/close 路径**。
- 真实 partial Header 残留：**已验证**。
- R1/R2/R3：**保持通过**。
- 新增 P0/P1：**无**。
- 是否具备 R4 最终回归与验收准备条件：**具备**。

**PASS**（具备申请最终独立验收条件，不等于 C1-B 已正式独立验收，也不等于获得 C1-C 授权）。
