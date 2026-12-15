# Delivery Report (V0.9)

## Status

**V0.9 LocalSim simulated trading system — CONDITIONAL PASS.**

**V0.9 performance stability (2026-12-15 controlled verification) — PASS within the V0.9 simulated-system boundary.**

- `CoreLoop` → Risk/OMS → Coordinator/Worker → Replay → Reconciliation → `JournaledDispatchGate` → `LocalSim` call chain reviewed; no reachable P0/P1.
- 2026-12-15 performance stability task: clean Release build reproduced the historical baseline across 12 independent rounds (CoreLoop P50 0.5µs; Journaled Order P50 median 1009.3µs; Flush total P50 647.8µs; throughput 1.85M/s and 883.5/s respectively). The slower single-run values in the prior acceptance record were not reproduced; controlled P/E-affinity, background CPU and background disk experiments show external sensitivity, while the exact prior-acceptance cause remains unconfirmed due to missing provenance/isolation records. Full report: `docs/PERFORMANCE_STABILITY_REPORT.md`; concise evidence: `docs/acceptance/2026-12-15-performance-stability-evidence.json`; historical baseline unchanged in `docs/PERFORMANCE.md` and `docs/acceptance/2026-12-15-final-evidence.json`.
- 30-minute controlled `--soak 1800` run: 22,880 cycles, 45,760 accepted orders, 22,880 risk rejections, 22,880 duplicate fills, 0 failures, 1,174/1,174 batch/idle journals replayed `Complete`; handles constant 52, private memory plateau ~2.0–2.4MB (harness-retained samples + allocator), queue high-water 1, max in-flight 1, no idle busy-spin; worker/coordinator checks 1,174/1,174. Not a production-grade long soak.
- Source changes in this performance task: only the read-only diagnostic accessor `LocalSimJournaledRuntime::coordinator_snapshot()` and `--soak` harness in `tests/r4_localsim_demo.cpp`, plus documentation/evidence; no business logic, journal format, Durable/ACK boundary, risk/gate safety condition, or synchronization semantics changed. Existing `--bench`/probe measurement definitions were not changed.
- Stress 512 cycles (3 independent Release runs): 1024 accepted orders, 512 risk rejections, 512 duplicate fills, 0 failures; elapsed 2.98–3.07s; order P50 988.4–989.8µs, P99 1465.9–1611.2µs. Reproduces historical ~3s/P99≈1.61ms baseline.
- Debug/Release/MSVC-ASan: 763/763 PASS in all three configurations (fresh rebuild); `/W4 /WX`: zero C/C++ warnings; ASan: zero markers.
- Targeted Release suites: R2B4B cross-process crash recovery 20/20 PASS; R4/GATE/LOCALSIM/DISPATCH 34/34 PASS; JOURNAL/CORE_REPLAY/R4-LocalSim focused 319/319 PASS; fresh Demo replay_status=2, failure=0.
- GitHub Actions CI: `.github/workflows/ci.yml` runs Debug build+CTest, Release build+CTest and Release Demo on windows-2022; final push result is reported in the delivery summary. (CI does not include MSVC ASan/performance runs; those were executed locally with evidence above.)

## What is delivered (V0.9, may be announced)

- C++20 simulated trading system.
- Low-latency in-memory trading core (`CoreLoop` pure-memory empty-state P50≈0.5µs; state-scale cost documented and bounded).
- OMS, risk control, four-bucket position, funds, journal persistence, conditional internal crash recovery.
- Simulated external reconciliation, fail-closed send gate, `LocalSim` full business closed loop.
- Runnable Demo, Benchmark, Stress, Soak and diagnostic probes; reproducible crash probe; historical and controlled current performance baselines with all valid rounds, variability, controlled environment-sensitivity experiments and root-cause analysis.

## What is NOT delivered (must not be announced)

- Real CTP / live trading capability.
- Production-trusted `RecoveryCertificate` / real external account reconciliation.
- Unverified `EmergencyCancel` special path.
- Physical power-loss safety / TSan / production-grade long soak (days/weeks; the 30-minute controlled run is not equivalent) / production SLA / hard real-time guarantees.

## V1.0 prerequisites

See `docs/ROADMAP.md` §V1.0 (CTP SDK, test environment, trusted identity, `RecoveryCertificate`, production gate, verification environment).

## Historical records

Iterative working notes (ROUNDxx, M1A/M1B/M1C/M1D phase reports, probe logs) are not part of the current baseline. The historical index is `docs/_archive/README.md`; originals are preserved on `archive/pre-repository-cleanup-2026-12-15` at `bbd75cfaa18e8f46ed3d4c4f868d1b7276aaddf1` (recovery commands are in that index). They are not current-version claims.
