# M1D Phase C C0 Final Independent Review

日期：2026-12-05（Asia/Tokyo）。本轮只做只读独立审查；未修改生产源码、测试、CMake 或既有证据，未 commit、push、reset、clean、checkout。

## 1. 基线核查

- 仓库根目录：`D:\HFT Market Making & Execution Infrastructure`
- 分支：`main`
- 实际 HEAD：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- `origin/main`：`c6b687acb8681f713becdf9cf5b1dc4a73576535`
- 工作树：仅 `.idea/` 未跟踪；无已修改源码/测试/CMake。
- 说明：任务书写“预期 HEAD `f1bb5ac...`”，但实际仓库已经包含 C0 提交 `c6b687a...`。这是同一仓库、同一分支的 HEAD 前移，不是跨仓库；C0 证据中的 `f1bb5ac...` 是修复前基线。
- `M1D_PHASE_C_C0_FINAL_REVIEW.md` 在审查开始时不存在；本报告为新增交付物。

## 2. C0-01 FileHeader journalId padding

**结论：通过。**

证据：

- `project03/src/journal_format.cpp:141` 先限制 `journal_length` 为 `1..128`。
- `project03/src/journal_format.cpp:142` 使用 `zero_bytes(view, 40 + journal_length, 128 - journal_length)` 校验有效长度之后的全部 padding。
- 非零 padding 且 CRC 正确时返回 `JournalFormatError::UnsupportedFlags`，与 `M1D_JOURNAL_FORMAT.md` 的 reserved/非零 flags 分类一致。
- `project03/tests/journal_format_tests.cpp:226-230` 构造非零 padding 并重算 FileHeader CRC，断言 `UnsupportedFlags`。
- 合法 Header 仍由零初始化 vector 编码，`project03/tests/journal_format_tests.cpp:117-121` 的 golden bytes 未变化。
- 编码端 `project03/src/journal_format.cpp:121-129` 与解码端 canonical 规则一致：有效长度后必须为零。

P2 测试覆盖说明：当前测试只翻转 `40 + length` 的第一个 padding 字节；源码检查覆盖全部 padding。建议后续补最后一个 padding 字节和 `length=128` 边界，但不阻断 C0。

## 3. C0-02 TestPeer 与 ODR 审查

### 3.1 逐项回答

1. **`P03_TESTING` 是否改变 `JournalWriter` 类定义？**
   是。`project03/include/p03/journal_writer.hpp:52-54` 在 `P03_TESTING` 下增加 `friend struct JournalWriterTestPeer;`。它不改变数据成员布局、虚表或内联函数，但确实改变了类定义的 token 序列。

2. **生产与测试编译单元是否存在相同类的不同定义？**
   存在两套编译定义：生产 `p03_persistence` 不定义 `P03_TESTING`；测试 `p03_persistence_test` 定义 `P03_TESTING`。因此 `JournalWriter` 在两个静态库的目标文件中不是同一 token 定义。

3. **两个静态库是否可能同时进入同一个最终链接目标？**
   当前 CMake 中没有任何目标同时链接 `p03_persistence` 和 `p03_persistence_test`。`p03_tests` 只链接 `p03_persistence_test`（`project03/CMakeLists.txt:79`）。因此当前不存在同时进入同一最终链接目标的路径。

4. **是否存在宏定义通过 PUBLIC/INTERFACE 传播到生产目标？**
   否。`project03/CMakeLists.txt:43` 和 `:80` 都是 `PRIVATE P03_TESTING`；生产 `p03_persistence` 没有该定义。

5. **不同翻译单元看到的类定义是否一致？**
   在当前每个最终链接目标内一致：`p03_tests` 的所有 TU 和 `p03_persistence_test` 的 TU 都带 `P03_TESTING`；生产目标若被使用，其 TU 都不带。没有最终目标混合两套定义。

6. **是否存在违反 ODR 的风险，即使当前 MSVC 测试通过？**
   当前链接图下没有实际 ODR 违规；存在未来误用风险。`p03_persistence_test` 使用 `PUBLIC include` 但 `PRIVATE P03_TESTING`，任何未来目标若链接该测试库却不定义 `P03_TESTING`，会看到与库内 `journal_writer.cpp` 不同的类定义。若未来某目标同时链接两个库，也会形成 ODR 风险。

7. **是否存在 ABI、布局、内联函数或链接方面的潜在问题？**
   `friend` 不改变布局/ABI；当前没有内联成员函数依赖该 friend。主要风险是测试库接口的宏传播约定，不是当前 ABI。

8. **负向编译 probe 是否真正验证生产模式不可访问 private 状态？**
   是，但只验证访问隔离。`project03/evidence-local/2026-12-04-m1d-c0/peer-negative-compile.log:2-4` 显示未定义 `P03_TESTING` 时访问 `next_batch_` 触发 C2248。它不验证 ODR/链接一致性。

### 3.2 发现与最小调整

**P2-1：测试库存在潜在 ODR 误用风险。**

- 文件：`project03/CMakeLists.txt:41-43`、`:79-80`；`project03/include/p03/journal_writer.hpp:52-54`。
- 触发条件：未来目标链接 `p03_persistence_test` 但未定义 `P03_TESTING`，或同时链接 `p03_persistence` 与 `p03_persistence_test`。
- 源码证据：测试库 `PRIVATE P03_TESTING` + `PUBLIC include`；生产库无 friend。
- 实际影响：当前无影响；未来可能出现不同 TU 的 `JournalWriter` 定义，属于 ODR/链接一致性风险。
- 最小修复：将 `p03_persistence_test` 的 `P03_TESTING` 改为 `PUBLIC`，让所有链接测试库的目标自动看到同一 friend 定义；同时在 CMake 中明确禁止生产库与测试库同时链接。无需重构测试框架。

## 4. C0-03 精确错误分支

**结论：通过。**

- `project03/tests/journal_format_tests.cpp:76-80` 将单 record 的 payload length 改为小于 `recordsBytes`，重算 payload CRC 和 record header CRC。
- 解码路径在 `project03/src/journal_format.cpp:237` 先做记录区边界检查，再在 `:243` 的 `offset != journal_batch_header_size + records_bytes` 返回 `InvalidLength`。
- 测试断言具体 `JournalFormatError::InvalidLength`，不是弱断言 `!= None`。
- 该 fixture 不会先命中 CRC 错误；修改的 payload CRC 与 record header CRC 均已重算。

## 5. C0-04 完整旧 80B fixture

**结论：通过。**

- `project03/tests/journal_format_tests.cpp:202-225` 构造完整旧格式：80B header + 32B record header + 4B payload + 64B trailer。
- 旧 header 的 `headerSize=80`，`project03/src/journal_format.cpp:204` 在 208B 解码器入口返回 `InvalidLength`。
- 测试断言 `InvalidLength`，不静默转换、不猜测旧格式。
- 该 fixture 独立于生产编码函数，使用固定字段和 CRC。

## 6. 独立验证与证据

- `project03/evidence-local/2026-12-04-m1d-c0/checksums.sha256`：19/19 SHA256 校验通过。
- Debug CTest：402/402；p03_tests 401 cases / 0 failed / 94,337 assertions。
- Release CTest：402/402；同 aggregate。
- MSVC ASan CTest：402/402；stderr 空；ASan 报告无。
- Worker death test、Adapter Ingress tests、C0 专项测试：证据中包含并通过。
- 生产模式负向编译：C2248，exit=2。
- TSan：未执行；环境无 TSan 工具链。C0 无 JournalFile/Writer 线程，ASan 不能替代 TSan。
- 本轮未重新执行全量 CTest：当前工作树没有 build 目录，且本轮要求只读、避免重复已完成验证；以源码审查 + 19/19 校验证据为准。

## 7. 其他发现

- **P3-1：`project03/docs/M1D_PHASE_C_ARCHITECTURE.md:34` 仍写“`p03_persistence` 只被 `p03_tests` 链接”。** C0 后实际是 `p03_persistence_test` 被 `p03_tests` 链接；建议文档同步。
- **P3-2：C0 报告中的 HEAD/未提交状态是修复前基线。** 当前 HEAD 已前移到 C0 提交；证据保留历史值，不应改写。
- 未发现 P0/P1。

## 8. 最终结论

1. 四项 C0 任务：真正完成。
2. TestPeer ODR：当前链接图无实际 ODR 违规；存在 P2 级未来误用风险。
3. 生产模式访问隔离：有效；负向编译 probe 通过。
4. 格式与测试：可信；padding、精确 `InvalidLength`、完整旧 80B fixture 均成立。
5. P0/P1：无。
6. 是否建议进入 C1：建议，但 C1 真实文件 I/O 仍需单独实施授权。

**PASS**
