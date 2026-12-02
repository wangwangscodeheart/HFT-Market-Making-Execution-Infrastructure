# 2026-11-30 PROJECT 03 恢复审计原始证据

这些是本地新证据，不等于已经提交/上传。业务源码和历史证据未改变。

## 已完成

- `../2026-11-30-resume-debug-01/`、`../2026-11-30-resume-release-01/`：原 build-msvc.ps1 生成的全套构建/CTest/JUnit/聚合测试/演示/导出/三诊断/源码与 UI 清单/40 个产物哈希；run-status completed、exit 0。
- `debug-invocation.txt`、`release-invocation.txt`：外层启动输出，完整编译/测试输出在上面的运行目录。
- `*-verify-run.txt`、`*-check-evidence.txt`、`*-check-core-benchmark.txt`、`*-check-funds-benchmark.txt`：8 条 Node 校验输出；退出码在 `validator-exit-codes.json`。
- `asan-build/`、`msvc-asan-build-and-test.txt`、`asan-junit.xml`：新的 Ninja RelWithDebInfo 手工 MSVC ASan 构建及 342 例结果。长命令原 shell 退出码未保留，不能补造。
- `asan-direct-recheck-status.json`、`asan-direct-recheck-p03_tests.txt` 和两个 demo 日志：随后直接复跑的独立真实退出码，均 0；聚合 342 例、28,988 次检查；未覆写前一次 CTest 文件。
- `freeze-source-delta.json`：直接读取原 ZIP 的条目流比较；112 个构建/源码/脚本文件 + V1.1 + 10 ADR，共 123 个逐字节相同，包括两份未接入 Bridge 草稿。范围与每项 SHA 在 JSON 中。
- `deterministic-output-comparison.json`：14 份封存定义功能输出 + 2 份 Demo 日志，在新 Debug/Release、ZIP 内封存 Debug/Release、ZIP 内第 67 轮 Debug/Release 六套之间逐字节相同；96 个实际 hash 与各 run-status 一致；排除性能计时。
- `environment-observation.json`：查询时硬件/OS/电源和 ASan flags 记录；不是执行时亲和/频率/温度证明。三套构建重叠，诊断延迟不用于正式性能结论。
- `toolchain-availability.txt`：Python 别名不可用、未发现可用 Linux 发行版/目标工具链，UBSan/TSan 等不计通过。
- `handover-inventory-check.json`、`check-handover-inventory.ps1`：只读大小/SHA/文件集合检查，194 个清单文件及 17 份来源原件匹配；5 个排除输出仅查存在/非空。不是原 Python 检查器，不含 XML/ZIP CRC/语义检查。

`freeze-source-delta.ps1`、`deterministic-output-comparison.ps1` 为本轮只读比较辅助脚本；它们拒绝覆盖既有输出，复跑需显式使用新输出路径。

## 日期与范围

整包 ZIP 的新 SHA 校验实际在 11 月 25 日完成，见 `../2026-11-25-resume-audit/freeze-zip-checksum.txt`；11 月 30 日没有重新计算整包 SHA。11 月 25 日 Debug/Release 完成；11 月 28 日的 started/部分 ASan 记录是中断，不计通过，全部保留。

本轮未执行会改写历史结果的 Python 交接检查器，也未执行会覆写历史测试矩阵的 report-m1a.cjs。清单子集校验若存在，以其单独 JSON 定义的范围为准，不宣称原检查器全部检查通过。

结论与后续方案见 `../../docs/ENGINEERING_RECOVERY_AUDIT_2026-11-30.md` 及其链接。`checksums.sha256` 是本目录最终非递归文件的字节清单，排除自身和构建目录；Debug/Release 的产物由各自 run-status 的 40 项独立校验覆盖，不能混称清单覆盖整个仓库。
