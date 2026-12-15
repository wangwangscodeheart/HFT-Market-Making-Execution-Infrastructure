# HFT Market Making & Execution Infrastructure

PROJECT 03 — C++20 low-latency trading execution and journal-recovery infrastructure (buy-side execution layer).

**Current delivery: V0.9 — LocalSim simulated trading system.** This is **not** a production execution system. There is no CTP SDK, no real account login, no real order entry, no real market data, and the production dispatch gate stays closed without a valid `RecoveryCertificate`.

## Repository entry

The C++ project lives under `project03/`:

```
project03/            C++20 trading engine (CMake entry: project03/CMakeLists.txt)
  include/p03/        Public headers
  src/                Production sources
  tests/              CTest suite + crash/fault probes
  examples/           Example programs
  diagnostics/        Performance probes / benchmarks
  scripts/            Build and capture scripts (PowerShell)
  docs/               Formal engineering documentation
  demos/              (repo root) JS/HTML workstation visualization
```

Formal docs: `project03/docs/` — `ARCHITECTURE.md`, `BUSINESS_INVARIANTS.md`, `JOURNAL_AND_RECOVERY.md`, `RECONCILIATION.md`, `DISPATCH_GATE.md`, `PERFORMANCE.md`, `TESTING.md`, `LIMITATIONS.md`, `ROADMAP.md`, `DELIVERY_REPORT.md`, `adr/ADR001–ADR010.md`. Superseded development notes are removed from `main` and indexed in `project03/docs/_archive/README.md`; originals remain recoverable from `archive/pre-repository-cleanup-2026-12-15` at `bbd75cfaa18e8f46ed3d4c4f868d1b7276aaddf1`.

## Core capabilities (V0.9)

- **Deterministic single-writer core** — `CoreLoop::step` is the only business-writing entry point; all other code reads const views.
- **OMS / Risk / Funds / Position** — order four-state machine, risk pre-allocation, funds coverage evidence, four-bucket position (LongToday/LongYesterday/ShortToday/ShortYesterday).
- **Append-only journal** — CRC'd batch/record format, WAL-style write with `FILE_FLAG_WRITE_THROUGH`, Durable/ACK persistence boundary.
- **Journal coordinator / worker** — Input Durable + ACK → `CoreLoop::step` → Decision Durable linearization over a bounded admission queue.
- **Crash recovery / deterministic replay** — read-only prefix scan (R1 Scanner), Marker Config/Anchor rebuild, event-by-event `CoreState` replay with `StepResult`/Digest comparison.
- **Reconciliation** — controlled `FakeSource` external evidence; pure `Candidate` judgment (not an authorization).
- **Fail-closed dispatch gate** — `JournaledDispatchGate` serializes Claim/Commit/Kill under one mutex; production endpoint closed without `RecoveryCertificate`; `LocalSim` bound to `p03.localsim.v1`.
- **LocalSim closed loop** — simulated counterparty with journaled order/cancel/trade reports, replay verification.
- **Demo / Benchmark / Stress** — runnable `p03_r4_localsim_demo`, `--bench`, `--stress N`.

## What V0.9 does NOT provide

- Real CTP / live trading, real account login, real order entry.
- Production-trusted `RecoveryCertificate` or real external reconciliation.
- Physical power-loss safety, TSan, long soak, or production SLA.
- End-to-end real-exchange latency.

These are explicitly V1.0/R5 scope (see `project03/docs/ROADMAP.md`).

## Latency boundaries (do not conflate)

| Boundary | Meaning |
|---|---|
| Pure in-memory CoreLoop | sub-µs step, no journal |
| Journaled Order | journal write/sync + ACK + gate + LocalSim (~1 ms) |
| LocalSim closed loop | simulated counterparty only, no network |
| Real exchange end-to-end | not implemented |

## Build (Windows / MSVC — verified environment)

From `project03/`:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

Release:

```powershell
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Demo / Benchmark / Stress

From `project03/build/Release/`:

```powershell
.\p03_r4_localsim_demo.exe              # default closed-loop demo
.\p03_r4_localsim_demo.exe --bench      # segmented benchmark (CoreLoop / journaled order / gate / journal / flush)
.\p03_r4_localsim_demo.exe --stress 512 # short stress: quotes, fills, cancels, dedup, risk rejections
.\p03_r4_localsim_demo.exe --journal <path>
```

Demo output (example):

```
buy_error=0 buy_order=1 buy_permit=1
sell_error=0 sell_order=2 sell_permit=2
fill1_error=0 fill2_error=0
cancel_error=0 cancel_reports=2
gate_total=3 returned=3 ...
replay_status=2 replay_failure=0 replay_orders=2 replay_trades=2 replay_position=2
```

## Performance baseline (Release, short-term, not SLA)

Environment: Intel Core i7-14650HX, Windows 11, 16 GB RAM, MSVC Release, no CTP/network.

- CoreLoop Step: P50≈0.5µs, P99≈0.7µs, ≈1.79M/s (n=1,000,000, pure memory)
- Journaled Order: P50≈1.01ms, P99≈1.56ms, ≈934/s (n=1024)
- FlushFileBuffers: total P50≈0.65ms, 4 calls/order
- Stress 512: 0 failures; order P50≈0.98ms, P99≈1.61ms

Pre-optimization journaled order P50≈63ms (root cause: `sleep_for(1ms)` coordinator polling under Windows timer quantization); reduced to ≈1ms without changing journal format, ACK, or write sequence.

## Test matrix

Debug / Release / MSVC ASan: 763/763 PASS each; `/W4 /WX` zero warnings; R4 gate/LocalSim 7/7; R3 related 159/159. Tests regenerated by a clean rebuild — not cited from history. Machine-readable final acceptance evidence: `project03/docs/acceptance/2026-12-15-final-evidence.json`.

## License / audience

Intended for C++ high-performance trading-system engineers and technical reviewers. See `project03/docs/LIMITATIONS.md` for the honest capability boundary.
