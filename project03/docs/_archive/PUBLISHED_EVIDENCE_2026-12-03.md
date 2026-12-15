# 2026-12-03 性能诊断与文本证据发布

本次按用户要求提交并推送两个已完成的诊断切片：完整 `CoreLoop::step` 分路径延迟基线、独立的当前线程 C++ 分配计数。起点为 GitHub main 的 `448f2354c9b65d591f788def9f718f8bc693e4d9`，目标仓库仍为 `wangwangscodeheart/HFT-Market-Making-Execution-Infrastructure`，不涉及旧撮合仓库或 Gitee。

## 发布范围

新增独立 diagnostics、对应采集/校验脚本和两份报告；CMake 只增加两个目标，README 补充导航。业务 `src/`、`include/` 和既有业务测试保持不变。分配替换仅链接分配诊断目标，不进入正常业务库或延迟目标。

以下目录相对 `project03/evidence-local/`，只发布全部顶层原始文件：

- `2026-12-02-path-baseline-01`：元数据采集被中止的原始尝试与独立中止说明，性能样本为 0；保留原 started 状态，不改写为成功。
- `2026-12-02-path-baseline-02`、`2026-12-02-path-verification-02`：五轮延迟原始样本、环境/编译元数据、校验与拒绝测试、汇总和原 SHA-256 清单。
- `2026-12-02-path-debug-02`、`2026-12-02-path-release-02`：最终延迟阶段 Debug/Release 构建的顶层源码清单、状态、CTest/JUnit、聚合/导出及构建日志。
- `2026-12-03-allocation-capture-01`、`2026-12-03-allocation-verification-01`：五轮分配原始样本、计数器自检、校验/拒绝测试、闭环记录、汇总和原 SHA-256 清单。
- `2026-12-03-allocation-debug-01`、`2026-12-03-allocation-release-01`：分配阶段 Debug/Release 构建的全部顶层原始文本文件。

共 347 份证据文件；完整路径、字节数和 SHA-256 见 [发布字节清单](PUBLISHED_EVIDENCE_2026-12-03.json)。九个目录各自使用 `.gitattributes` 的 `-text`，防止 Windows/Git 换行转换破坏原字节及旧 checksum。原四份阶段清单共 205 项（56+43+43+63）均从 Git 索引中的 blob 重新验证，不重生成原始哈希。

## 不随包上传

不上传子目录 `build/`、CMake 缓存、EXE/OBJ/LIB/PDB、`source/` 或 `ui-source/` 快照；不重发旧 ZIP 或 LFS 分片。`build.make`/`flags.make` 是采集时保存的顶层配置证据，不是构建树。

因此 `run-status` 中的产物哈希和 archived-source 记录仍是本机实际执行的原始记录，**不代表克隆后已有这些二进制或快照**。文本包不能直接运行 `verify-run` 来证明缺失材料；复验当前代码应使用全新 RunName 完整构建，再核验对应新输出。原始文件中的绝对路径、dirty 状态、“尚未提交/推送”描述是采集时事实，不作历史改写；当前发布状态以本页和 Git 历史为准。

## 已有结果与边界

两阶段的最终 Debug/Release 均各 345/345，聚合各 93,924 次业务检查。延迟阶段五轮共 40,000 个计时 step，数据保留明显抖动且不支持可信 P99.9；分配阶段五轮共 2,000 次观察，计数器自检 20 组/70 次检查。两阶段不同源码指纹、不同程序、不同测量目的分开保存，不把计数运行作为普通 Release 延迟结果。

没有新增 Sanitizer、Linux、CPU profiling、完整吞吐、真实 Writer 或生产链路结果。分配数据不是 malloc/RSS/存活堆/峰值/泄漏证明，也没有优化前后收益。本提交不是生产上线或正式用户验收。

发布前重新核对每份已选文件与 Git blob 的字节；推送后核对远端 main 的提交 ID。报告中的复现命令同时修正为脚本允许的连字符 run 名称，仅修正文档，不修改测试过的脚本或封存证据。
