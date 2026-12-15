# Architecture

PROJECT 03 is a C++20 low-latency trading execution and journal-recovery infrastructure. It is a **simulated trading system (V0.9)**, not a production execution system: there is no CTP SDK, no real account login, no real order entry, and no production dispatch authorization.

## Design principles

- **Deterministic single-writer core.** `CoreLoop::step(event, logicalTime)` is the only business-writing entry point. All other code reads const views.
- **Append-only journal.** Every durable business decision is recorded before it becomes externally visible (Durable / ACK contract).
- **Explicit state machines.** OMS order four-state, Risk pre-allocation, four-bucket position, Funds coverage evidence.
- **Fail-closed dispatch gate.** `JournaledDispatchGate` serializes Claim / Commit / Kill under one mutex; production endpoint stays closed without a valid `RecoveryCertificate`.
- **Deterministic replay / recovery.** A new process reopens the journal read-only, scans the prefix (R1 Scanner), rebuilds an isolated `CoreLoop` from the Marker Config/Anchor, and replays event-by-event comparing `StepResult`/Digest.
- **LocalSim only.** External venue is `LocalSimVenue` bound to profile `p03.localsim.v1`; it cannot reach CTP production.

## Layer overview

```
ReferenceMark / strategy quotes
        v
CoreLoop (single writer, candidate transaction)
   -> Risk  -> OMS  -> Position (four buckets)  -> Funds
   -> JournalCoordinator (submit -> Durable/ACK -> step -> Decision Durable)
        v
JournaledDispatchGate (fail-closed, kill/claim/commit linearization)
        v
LocalSimVenue (simulated counterparty) -> Working/Terminal/Trade/Cancel reports
        v
JournalCoordinator persists reports -> CoreLoop position/funds update
        v
Journal Replay (read-only scanner + deterministic CoreState replay)
```

## Module map

| Module | Path | Responsibility |
|---|---|---|
| Strong types / errors | `include/p03/types.hpp`, `src/types.cpp` | Strong IDs, integer price/qty, trading day, evidence source, overflow checks |
| Reference data | `include/p03/reference_data.hpp`, `src/reference_data.cpp` | Contract price/qty constraints, trading calendar |
| Business core | `include/p03/core.hpp`, `src/core.cpp` | `CoreLoop::step`; candidate state, risk, OMS, position, funds, halt/cross-day |
| OMS / Risk / Funds / Position | `include/p03/{oms,risk,funds,positions}.hpp` | Order four-state, risk pre-allocation, funds coverage evidence, four-bucket position |
| Ledger | `include/p03/ledger.hpp`, `src/ledger.cpp` | `TradeKey` economic-trade dedup, conflict/exception ledger |
| Journal format / file / writer | `include/p03/journal_{format,file,writer}.hpp`, `src/journal_{format,file_win,journal_writer,journal_file_sink}.cpp` | Append-only batch/record format, CRC, WAL-style write + Durable sync |
| Coordinator / Worker | `include/p03/journal_{coordinator,worker,admission}.hpp`, `src/journal_{coordinator,worker,admission}.cpp` | Input Durable/ACK -> step -> Decision Durable linearization, bounded admission queue |
| Scanner / Replay | `include/p03/journal_scan.hpp`, `include/p03/core_replay.hpp`, `src/journal_scan.cpp`, `src/core_replay.cpp` | Read-only prefix scan, Marker/Config/Anchor, Decision/Digest verification, deterministic CoreState replay |
| Recovery evidence / Reconciliation | `include/p03/r3*.hpp`, `src/r3*.cpp` | Trusted identity shape, coverage evidence, FakeSource, OMS/trade/position/funds reconciliation, Candidate pure judgment |
| Dispatch gate | `include/p03/journaled_dispatch_gate.hpp`, `src/journaled_dispatch_gate.cpp` | Journal ACK/durable, Kill/claim linearization, Generation/Fence, LocalSim-only authorization |
| LocalSim runtime | `include/p03/local_sim_journaled_runtime.hpp`, `src/local_sim_journaled_runtime.cpp`, `src/local_sim.cpp` | Simulated counterparty, journaled order/cancel/trade closed loop, replay verification |

## Build entry

Configure and build from `project03/`:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

Production and test targets are compiled with `/W4 /WX` (MSVC) or `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror` (GCC/Clang). `BUILD_TESTING` gates the CTest suite.
