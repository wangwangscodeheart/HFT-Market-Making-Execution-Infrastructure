# Limitations

## V0.9 is a simulated trading system, not production

- **No real CTP**: no CTP SDK, no `TraderAPI`/`MdAPI`, no account login, no real market data, no real order entry/cancel. `SdkUnavailable` retained.
- **No trusted `RecoveryCertificate`**: production `JournaledDispatchGate` endpoint permanently closed; `Candidate` is not an authorization.
- **No real external reconciliation**: external evidence is `FakeSource`/controlled simulation; no real account/order/trade/position/funds against real statements.
- **No `EmergencyCancel` special path** (ADR008): cancel is handled inside the same gate; kill blocks new orders; no expanded special privilege.
- **No physical power-loss / full-project TSan / long soak / production SLA**: process termination is not power loss; ASan covers normal-exit paths only; strong-kill producer does not pass the exit preconditions check. A focused Linux `linux-tsan-gate` CI job runs the real TSan runtime on `journaled_dispatch_gate.cpp` + the concurrency probe (baseline data race reproduced, fixed gate clean), but the full Windows-only project has not been TSan-verified.
- **Short-term/controlled performance baselines only**: journaled orders still perform 4 real `FlushFileBuffers` per order; no end-to-end low-latency SLA declared. The 30-minute `--soak 1800` run (2026-12-15) is a controlled short/medium-term stability test, **not** a production-grade long soak; 60-minute extension was not performed.
- **Performance measurement boundaries**: results are sensitive to P-Core/E-Core placement, background CPU load, background disk Flush contention, Windows timer quantization (~15.6 ms in wait fallback/sleep) and power/thermal state. Hardware PMU counters, per-core dynamic frequency and CPU die temperature were not available. P99.9 in n=1024 benchmarks is tail-sample limited; pure-memory CoreLoop P50 0.5µs is empty-state only.
- **CoreLoop state cost**: `CoreLoop::step` copies/recomputes/invariants the whole state and allocates per step; 63-order states measured ~44–69µs with ~771–1,149 allocations per step (bounded by `CapacityLimits`). This is a known V0.9 design cost, not fixed in this round.
- **Wait fallback quantization**: coordinator wait is 2 ms yield spin + 1 ms `sleep_for` fallback; under CPU saturation the fallback aligns to Windows ~15.6 ms timer granularity and can inflate latency. No sync/durability semantics were changed.
- **Runtime/Gate capacity**: gate is fixed at 64 slots and never reuses permit slots within a Runtime; sustained runs require batch Runtime/Journal lifecycle switching. Soak replayed and cleaned each batch's Journal.

## State boundaries

- `ReplayResult`, `Candidate`, `ReadyPaused` do not equal external trading facts or live-send permission.
- Default demo journal is not auto-cleaned (use `--journal <path>`); `--soak` cleans its per-batch temporary Journals and directory.
- `PositionAnchor` is a startup fixture baseline; no anchor reload/snapshot restore.
- `LocalSimJournaledRuntime` / `LocalSimVenue` are single-owner lifecycles; `gate_snapshot()` and `coordinator_snapshot()` forward to internally synchronized snapshots, but venue mutation/query calls are not safe concurrently with another thread. `LocalAdapterSession::ingress_snapshot()` is owner-thread-only; `gate_snapshot()`/`wake_snapshot()` remain internally synchronized.

## P2/P3 open items (V1.0 scope)

- Real CTP SDK / test counter / query / send / account login / external coverage protocol.
- Valid `RecoveryCertificate`, trusted identity, Generation/Audit authority.
- `EmergencyCancel` ADR008 special path.
- Full-project TSan / power loss / long soak (days/weeks) / production SLA verification.
- Hot-path allocation counting (now quantified by `core_allocation_probe`, not optimized), per-ACK wakeup decomposition, per-thread context-switch/migration counts, hardware PMU counters.
- Optional V1.0 event-driven coordinator wait to avoid timer-quantized fallback under contention; not implemented in V0.9 to preserve synchronization/durability semantics.
