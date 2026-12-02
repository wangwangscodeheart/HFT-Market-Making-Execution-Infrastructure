# 2026-12-01 契约收口证据

新运行：`../2026-12-01-contract-debug-01/`、`../2026-12-01-contract-release-01/`。均 completed/exit0，各 345 CTest、93,924 聚合检查、40 份构建产物哈希。

- `*-contracts.json`：新 gate 的 24 条映射，关联 93 个唯一用例 / 90,014 次整例检查；全套 345 / 93,924。不是正式验收。
- `*-contract-map.txt` / `*-contract-controls.txt`：正向与 34 个副本负控。
- `validation-exits.json`：15 条命令的真实/预期退出码，含两次拒绝覆盖及一次旧源码拒绝；负控预期 exit1，不计业务失败。
- 原 verify/evidence/core/funds 检查的日志也独立保留；未执行会覆写旧矩阵的 report-m1a.cjs。
- `functional-output-comparison.json`：新 Debug/Release 和 Nov30 历史 Release 的 14 份功能输出 + 2 个 Demo 共 48 项 hash 一致；排除测试数量/二进制/性能计时。
- `asan-attempt-01-status.json`、`run-asan.ps1`、`asan-source-manifest.json`：首次启动路径编码失败，未编译/测试；保留，不计通过。
- `run-asan-v2.ps1`、`asan-v2-status.json`、`asan-v2-source-manifest.json`、`asan-v2-build-and-test.txt`、`asan-v2-junit.xml`、`asan-v2-build/`：独立新目录成功运行；整链真实 exit0、源码未变。MSVC address-only，非 UBSan/LSan/TSan。
- `run-validations.ps1`、`compare-functional-outputs.ps1`：本次辅助工具；输出拒绝覆盖。它们不在业务编译输入目录中。

`checksums.sha256` 最终覆盖本目录非递归文件，排除自身及构建目录；Debug/Release 编译产物由各 run-status 的 40 项另核验。不声称覆盖整个仓库。原始 11 月 30 日证据清单不变。本地保存不等于已提交/发布。

完整解释在 `../../docs/M1A_CONTRACT_EVIDENCE_2026-12-01.md`。本轮构建重叠；诊断数值只作回归证据，不是正式性能报告。
