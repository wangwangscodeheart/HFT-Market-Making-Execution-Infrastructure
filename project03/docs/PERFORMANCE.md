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
