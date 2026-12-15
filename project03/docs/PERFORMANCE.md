# Performance

## Measurement basis

Environment: Intel Core i7-14650HX (16C/24T), Windows 11 10.0.26300, 16 GB RAM, MSVC Release build, single-process Demo `--bench`; no real CTP/network. These are **short-term baselines**, not long-term soak or production SLA. The machine-readable final acceptance summary is `docs/acceptance/2026-12-15-final-evidence.json`.

## Baselines (Release)

| Metric | Measured | Boundary |
|---|---|---|
| CoreLoop Step | P50≈0.5µs, P99≈0.7µs, P99.9≈1.6µs, ≈1.79M/s | Pure memory, n=1,000,000, no journal |
| Journaled Order | P50≈1.01ms, P99≈1.56ms, ≈934/s | SubmitOrder + WorkingReport, journal/ACK/gate/LocalSim, n=1024 |
| FlushFileBuffers | total P50≈0.65ms, 4 calls/order | Same conditions as journaled order |
| Dispatch Gate | claim/commit sub-microsecond | Fixed 64 slots, no new thread |
| Stress 512 cycles | 0 failures; order P50≈0.98ms, P99≈1.61ms | Short-term load, Release |

## Bottleneck and optimization

Pre-optimization journaled order P50≈63ms. Root cause was `JournalCoordinator` wait polling via `sleep_for(1ms)` under Windows timer quantization (~15.6ms/wait), two waits per submit (order stage + report stage) ≈ 60ms — **not** disk/fsync (flush total P50≈1.85ms).

Minimal change (no journal-format, ACK, or write-sequence change): coordinator wait polling became 2ms yield spin + 1ms fallback, preserving timeout, fault detection, durable/ACK boundary, and all synchronization semantics. Post-optimization journaled order P50≈1.01ms (≈62x), throughput ≈15.7/s → ≈934/s (≈59x). Flushes were not reduced and durable was not acknowledged early.

After optimization the dominant cost is 4 real `FlushFileBuffers` per order (≈0.65ms P50) plus journal/worker round-trip, encoding, and wait.

## Latency boundaries (must not be conflated)

- **Pure in-memory CoreLoop latency** — sub-microsecond step, no journal.
- **Journaled Order latency** — includes journal write/sync, ACK, gate, LocalSim (~1ms).
- **LocalSim simulated closed-loop latency** — simulated counterparty only, no network.
- **Real exchange end-to-end latency** — **not implemented**; no CTP, no production endpoint.

## Stress 512 (Release, short-term)

`stress_cycles=512`, `stress_accepted_orders=1024`, `stress_risk_rejections=512`, `stress_duplicate_fills=512`, `stress_failures=0`, elapsed ≈3s. Coverage: continuous two-way quotes, partial/full fills, cancels, duplicate-fill dedup, risk rejection, batch runtime restart, journal/replay loop. Not a long-term soak.

## CPU / memory

Idle probe 2s: CPU≈0%. `--bench` 1024 orders + 1M core steps: wall≈2.85s, CPU≈3.48s (≈122%). `--stress 512`: CPU≈4.03s (≈134%). Stress peak working set ≈5MB. No idle busy-wait; gate fixed 64 slots, queue bounded. No unbounded growth observed in idle/load. Thread context-switch and per-ACK wakeup breakdown not separately collected (P3).

## 2026-12-15 performance stability re-validation (V0.9 final)

The historical data and measurement basis above are preserved unchanged. This section adds the controlled repeatability/stability results from the V0.9 pre-seal performance stability task. Full evidence chain: `docs/PERFORMANCE_STABILITY_REPORT.md`; concise machine-readable data: `docs/acceptance/2026-12-15-performance-stability-evidence.json`. The earlier single-run acceptance numbers remain preserved in `docs/acceptance/2026-12-15-final-evidence.json` and are not deleted.

### Controlled environment and measurement isolation

- Clean out-of-tree Release build: Visual Studio 17 2022 x64, MSVC 19.44.35228.0, flags `/O2 /Ob2 /DNDEBUG`, `/W4 /WX`, no ASan; measurement binary SHA256 `c156f5c76be53f5475932ed3bc14319634f63ed8245c71c0f29beae3e0a0441e`.
- Host: Intel Core i7-14650HX (8 P-Core + 8 E-Core; 16C/24T), Windows 11 10.0.26300, 16 GB RAM, SSD/NTFS, power scheme Balanced, default normal priority/affinity. No compile/CTest/ASan was run concurrently with benchmark or soak measurements.
- QPC 10 MHz (100 ns); `NtQueryTimerResolution` min/max/current 156250/5000/10000 (100 ns units); `queue_signal_runtime_probe` 1 ms CV timeout measured P50≈15.8 ms, confirming Windows timer quantization in wait fallback. CPU thermal-zone perf counter sample ≈301 K (not CPU die temperature); per-core dynamic frequency/ hardware PMU counters were not available.

### 12 independent Release rounds (all valid rounds retained)

Each round is a separate `p03_r4_localsim_demo.exe --bench` process: 1,000,000 empty-state ReferenceMark CoreLoop steps + 1024 Journaled Orders. Cross-round statistics (median / min–max / CV):

| Metric | CoreLoop | Journaled Order |
|---|---|---|
| P50 | 0.5µs / 0.5–0.5µs / 0% | 1009.3µs / 992.4–1127.0µs / 3.5% |
| P95 | 0.6µs / 0.6–0.6µs / 0% | 1269.7µs / 1175.3–1926.4µs / 14.9% |
| P99 | 0.7µs / 0.6–1.1µs / 19.6% | 1692.9µs / 1349.7–2766.3µs / 21.3% |
| P99.9* | 1.7µs / 1.6–2.4µs / 12.6% | 15.19ms / 1.99–20.29ms / 48.8% |
| Max | 919.4µs / 230.7–3533.5µs / 78.1% | 17.56ms / 8.97–23.59ms / 20.5% |
| Throughput | 1,847,950/s / 1,798,570–1,898,350/s / 1.7% | 883.5/s / 741.7–934.3/s / 5.8% |

\* n=1024 P99.9 is determined by 1–2 tail samples; observation only, no strong conclusion. CoreLoop P50/P95 are limited by the 0.1µs output resolution.

Per-round proof (all 12 rows) is in `docs/PERFORMANCE_STABILITY_REPORT.md` §4.1 and the new evidence JSON. Median segments: `journal_input` P50 492.9µs, `report_journal` P50 492.1µs, `flush_total` P50 647.8µs (4 real flushes/order; P99 956.3µs; max 5.91ms), `write_total` P50 203.8µs, `venue_call` P50 5.9µs; Gate update/claim/commit <1µs. Process CPU 105%–122% of one core across main thread + worker; host background load 8.4%–25.5% during rounds (round 7 higher host load correlated with higher Journal latency).

### Controlled sensitivity experiments

| Condition | Rounds | Core P50 | Core P99 | Journal P50 | Journal P99 | Flush P50 |
|---|---:|---:|---:|---:|---:|---:|
| Default scheduling (baseline 12-round median) | 12 | 0.5µs | 0.7µs | 1009.3µs | 1692.9µs | 647.8µs |
| P-Core affinity (lp4) | 5 | 0.50µs | 1.00µs | 936.0µs | 1865.4µs | 593.2µs |
| E-Core affinity (lp18) | 5 | 0.90µs | 1.00µs | 1350.6µs | 3420.1µs | 744.9µs |
| Background CPU 4 busy loops | 3 | 0.60µs | 0.70µs | 1132.5µs | 1820.6µs | 682.5µs |
| Background CPU 12 busy loops | 3 | 0.70µs | 1.50µs | 1852.8µs | 2635.8µs | 945.9µs |
| Background CPU 24 busy loops (24 logical CPUs saturated) | 2 | 1.50µs | 1.90µs | 18327.4µs | 34480.5µs | 847.2µs |
| Background WriteThrough+Flush writer | 3 | 0.50µs | 0.70µs | 1498.1µs | 4417.4µs | 1038.2µs |

P-Core/E-Core affinity is diagnostic only and is not used by production architecture. At 24-way CPU saturation the coordinator wait fallback (`sleep_for(1ms)` after 2ms yield spin) aligns with Windows ~15.6ms timer quantization, raising Journaled Order P50/Max to ~18ms; background disk contention raises Journal P99.9/Max to ~64ms while CoreLoop remains unaffected. These experiments reproduce the direction and magnitude of the slower single-run acceptance record without any business-source change.

### CoreLoop state-scale and allocation bounds

- `core_state_benchmark`: working/filled 0→8→32→63 orders P50 0.7–0.8µs → 5.8–8.8µs → 22.8–28.8µs → 43.6–69.0µs.
- `core_path_benchmark`: background 0→63 orders ReferenceMark P50 0.8→50.0µs, SubmitOrder 1.5→56.8µs.
- `core_allocation_probe`: ReferenceMark empty 14 allocations/1,712B; 63 unfilled orders 771 allocations/81,344B; 63 filled orders 1,149 allocations/117,024B (stable within profile, control matches).
- This is the known cost of candidate-state copy/recompute/invariant/swap under `CapacityLimits`; it is not a regression. Pure-memory 0.5µs baseline only represents empty state.

### Stress 512 re-validation (Release)

Three independent Release runs: `stress_failures=0` in all; accepted orders 1024, risk rejections 512, duplicate fills 512; elapsed 2.98–3.07s; `stress_order` P50 988.4–989.8µs, P99 1465.9–1611.2µs, P99.9 7.57–13.33ms, max 13.15–20.14ms. This reproduces the historical ~3s/P99≈1.61ms baseline; the acceptance record's 14.57s/P99 13.06ms was not reproduced under controlled isolation.

### 30-minute sustained controlled run (`--soak 1800`)

- Result: **0 failures; 0 replay failures; 1,174/1,174 batch/idle journals replayed `Complete` (failure=None) after normal shutdown.**
- Workload: 30 × 60s windows (≈50s active + ≈10s idle with a Runtime open and idle), 20 cycles/batch with new Runtime/Journal per batch; 1,144 active batches + 30 idle phases; 22,880 cycles; 45,760 accepted orders; 22,880 risk rejections; 22,880 duplicate fills; 201,315,606 bytes journal written (bounded max file 175,989 bytes, files replayed and cleaned per batch); 45.1s total Replay time.
- Business/worker/queue: `failures=0`; worker/coordinator state checks 1,174/1,174 pass; no worker fault; Gate/Replay clean; admission queue high-water max 1, max in-flight 1, waiting push/pop 0; pending observed at boundaries 0.
- Latency/throughput per window: order P50 min/median/max 2.86/3.67/3.82ms; P99 5.53/5.91/11.64ms; throughput 24.7–26.0 accepted orders/s (paced ~64ms/cycle due to Windows timer quantization on `sleep_until`; low-duty periodic workload). Full-run 45,760 samples: P50 3.59ms, P95 5.29ms, P99 6.08ms, P99.9 20.18ms, Max 94.92ms.
- Trend: first 5 windows median P50 3.33ms/P99 5.77ms; last 5 windows median 3.70ms/P99 5.93ms; throughput 26.0→25.3/s (~2.7% lower), process CPU 30.3%→33.9% (+12%). This small drift mirrors lower effective CPU frequency/power/thermal state or core placement over 30 minutes; it is not accompanied by memory, handle, queue, worker, replay or business failure, and post-soak Release `--bench` immediately recovered baseline (Core P50 0.5µs; Journal P50 992.3µs; Flush P50 638.5µs). Actual frequency/temperature during soak was not measured, so exact drift cause remains unconfirmed.
- Resources: handles constant 52 across all 30 windows (max 52, final 52); private memory 1,244KB first window → 2,344KB final (peak 2,396KB), rising mostly in early windows and plateauing (bounded ~0.5MB expected for harness retained latency vector plus allocator state); working set 5,296KB → 6,320KB (peak 6,652KB); no continuous unbounded growth. Idle phase process CPU was 0ms in 29/30 windows and 15.625ms in one window (one OS timer tick over ~10s), i.e. no idle busy-spin.
- Scope: this 30-minute controlled run is not a production-grade long soak; 60-minute extension was not performed.

### Root-cause conclusion (history vs latest acceptance)

Same source, same verified Release configuration and same input model reproduce the historical baseline in all 12 isolated rounds. The latest single-run acceptance values (Core 3.1µs / Journal 4.9ms / Flush 1.9ms) were not reproduced; Debug build does not match their profile either. Controlled experiments confirm strong sensitivity to P/E scheduling, background CPU saturation (including timer-quantized wait fallback) and background disk Flush contention. Because the acceptance record lacks the exact binary hash, process isolation, affinity, background load and disk state, its precise cause cannot be proven retroactively and is explicitly marked unconfirmed. There is no evidence of a business-source performance regression; no performance-related production source changes were made.
