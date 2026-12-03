# Core path baseline 02：五进程原始证据

采集日期 2026-12-02（Asia/Tokyo）。这是 latency-only、closed-loop fresh-fixture 的第一切片，不是完整 M3、SLO、优化或生产验收。

- `capture-status.json`：completed/exit0；20 条实际过程记录，包括五个独立串行测量进程和各自校验，全部 exit0；源码前后匹配。
- `repeat-01.stdout` 至 `repeat-05.stdout`：原始 JSON，每轮 40 档、每档 200 样本，共 40,000 个 step；每轮另有 500 对时钟读数。对应 `*-validation.stdout` 记录状态/分位校验及 50 个内存负控。
- `summary.json`：重新核验原始输出及哈希后生成，各轮分位的范围不是 pooled 分位；低样本 P99.9 不受支持。
- `provenance.json`、`tracked-diff.patch`、`CMakeCXXCompiler.cmake`、`benchmark-flags.make`、`core-flags.make`：源码/构建/编译选项、版本及测量未包含的指标。`benchmark-build.make` 是采集结束后从同一未变构建树补存的实际 NMake 链接规则，非重新链接或重新测量。
- `machine-before.json`、每轮环境、`machine-after.json` 和各 power.stdout：CPU/OS/内存及电源原始输出（CP936字节），平衡方案；频率/温度/NUMA 未记录。五轮掩码 16777215，不绑核，未控制其他桌面活动。
- `source-before.stdout` / `source-after.stdout`：当前源码与构建归档及旧 40 份产物匹配；新测量 EXE SHA 单独在 capture-status/provenance 保存。

最终构建为 `../2026-12-02-path-debug-02/` 和 `../2026-12-02-path-release-02/`，各 345/345、93,924 检查。当前正确性/CLI复验见 `../2026-12-02-path-verification-02/`；中断的原采集目录 `../2026-12-02-path-baseline-01/` 保留，不算测量通过。

`checksums.sha256` 在收口时覆盖本目录顶层文件，排除自身，不涵盖整个构建树/仓库。摘要生成及封存辅助脚本在 verification-02；所有原始成功/失败文件保留。新数据和代码本地存在不等于已推 GitHub；先前已推的是 448f235。

详见 `../../docs/CORE_PATH_BASELINE_2026-12-02.md`。
