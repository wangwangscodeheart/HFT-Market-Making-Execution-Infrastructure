# Post-Freeze Concurrency Correctness Hardening Report (V0.9.2)

Date: 2026-12-16

- Repository: `git@github.com:wangwangscodeheart/HFT-Market-Making-Execution-Infrastructure.git` (PROJECT 03 / 老三)
- Branch: `main`
- Base commit: `5fcc3a24a0a92196cf1a491e2fb3db68d3b6faf7`
- Source fix commit: `206a07345f9cf3bc8d5589c213dc6b12f76f5824`
- Patch tag: `project03-v0.9.2-hardened` (annotated; historical tags unchanged)

## 0. Conclusion

- **Patch result: FINAL PATCH PASS — PROJECT 03 SEALED (post-freeze concurrency correctness patch scope).**
- Confirmed defect closed: all `JournaledDispatchGate::last_reason_` reads/writes now use the same `mutex_` critical section as Gate state; production fail-closed behavior, rejection priority, permit state machine, durable/ACK checks, evidence/fence verification and kill/claim/commit semantics are unchanged.
- Related-module audit found one adjacent owner-contract gap (`LocalAdapterSession::ingress_snapshot()` read owner-owned state without the owner-thread guard used by other owner-only accessors); fixed with `require_owner()` and covered by a regression test.
- Real ThreadSanitizer verification ran in dedicated Linux CI: the baseline gate source (`5fcc3a2`) reproduced the data race under TSan, and the fixed gate ran TSan-clean. The full Windows-only project still cannot be built under Linux TSan; see §11.
- Full verification: MSVC Debug 771/771 PASS, MSVC Release 771/771 PASS, MSVC ASan 771/771 PASS (zero ASan markers), targeted suites PASS, Demo/Stress PASS.
- The V0.9 product boundary is unchanged: LocalSim-only, no real CTP, no production `RecoveryCertificate`, production Dispatch Gate permanently closed, no new send path. Overall V0.9 delivery remains **CONDITIONAL PASS** outside this patch scope.

## 1. Original issue and source locations

Baseline `project03/src/journaled_dispatch_gate.cpp` at `5fcc3a2`:

- `last_reason()` (locked read): baseline lines 476–479.
- `enqueue_production()` wrote `last_reason_` at baseline lines 109–115 **without** `mutex_`.
- `enqueue_simulation()` wrote `last_reason_` before acquiring `mutex_` in four branches:
  1. wrong endpoint (`WrongEnvironment`) — baseline lines 119–123;
  2. invalid `SimulationDispatchAuthorization` shape (`InvalidInput`) — lines 124–128;
  3. wrong simulation profile/session (`WrongEnvironment`) — lines 129–134;
  4. existing `std::lock_guard lock(mutex_);` started only at line 135, after those writes.
- Locked writers using the same `mutex_`: `update_evidence()`, `claim()`, `try_commit_call()`, `call_returned()`, `mark_call_unknown()`, `abort_before_call()`, `kill()`, plus locked readers `snapshot()`, `permit()`, `kill_active()`, `last_reason()`.

Consequence: concurrent `last_reason()` (mutex lock/disjoint from unprotected writes) and any of the four rejection/production enqueue branches formed unsynchronized conflicting accesses to a non-atomic `JournaledGateReason`; C++ data race / undefined behavior. The remaining shared Gate state was already consistently locked.

## 2. Concurrency contract (Phase A)

Contract sources reviewed: root `README.md` (repository governance moved the former `project03/README.md` here; no `project03/README.md` exists at baseline), `project03/docs/DELIVERY_REPORT.md`, `PERFORMANCE_STABILITY_REPORT.md`, `DISPATCH_GATE.md`, `ARCHITECTURE.md`, `JOURNAL_AND_RECOVERY.md`, `LIMITATIONS.md`, `TESTING.md`, relevant `architecture/V1.1-approved.md` sections (§5, §7, thread model/one-short-critical-section rules), and implementation/tests.

1. **Cross-thread sharing**: `JournaledDispatchGate` is designed as a shared, single-mutex linearized gate. `DISPATCH_GATE.md` states all `enqueue`, `claim`, `commit`, `Kill` are linearized under one mutex, and every public mutating method and const query already used `mutex_` (except the four defective early branches). The single-threaded LocalSim demo does not define the Gate's threading contract.
2. **Enqueue callers**: any calling thread may call `enqueue_production()` / `enqueue_simulation()` synchronously; in `LocalSimJournaledRuntime` the owner thread is the normal caller, but the Gate API contract is caller-agnostic serialization.
3. **Readers**: any thread may call `snapshot()`, `permit()`, `kill_active()`, `last_reason()`. Each returns a copy/value under `mutex_`; under concurrent calls `last_reason()` is shared diagnostic state and may legitimately be overwritten by another operation. It is not guaranteed to equal a particular caller's just-returned `JournaledGateDecision.reason`; `Decision.reason` is the per-call result, `last_reason()` is the latest synchronized diagnostic write.
4. **`update_evidence` vs `claim`**: concurrent calls are supported and serialized; `claim()`/`try_commit_call()` evaluate eligibility against the evidence state at their own linearization point. No ordering between independent callers is promised.
5. **Kill vs enqueue/claim/commit**: `kill()` uses the same mutex. Kill before enqueue => valid simulation enqueue rejected (`Halted/KillActive`); kill before claim => queued permits become `AbortedBeforeCall`, claim returns halted/duplicate per state machine; kill after claim/before commit => commit fails, permit aborted; kill after commit => permit stays `CallCommitted` and gets `unknown_after_commit=true`, never auto-retried or treated as never-sent. Existing rejection priority (endpoint/shape/profile/session validation before kill) is preserved.
6. **Monitor thread**: the product creates no dedicated Gate monitor thread. Read-only query APIs (`snapshot`, `permit`, `kill_active`, `last_reason`, and `LocalSimJournaledRuntime::gate_snapshot()`, `coordinator_snapshot()`) are internally synchronized and safe to call concurrently with Gate/Coordinator mutations. `LocalAdapterSession::ingress_snapshot()` is owner-thread-only (now enforced). `LocalSimJournaledRuntime` overall is a single-owner runtime.
7. **`config_`**: immutable after construction; copy/assignment deleted; no public mutator. Safe to read inside/outside the lock.
8. **Gate linearization point**: every public operation's `mutex_` critical section. After the fix, `enqueue_production()` and the full `enqueue_simulation()` (including validation, duplicate/capacity checks, slot insertion and `last_reason_`) execute inside one critical section. `Decision` is the result at that linearization point.
9. **`last_reason_` semantic**: shared diagnostic value that must participate in the same `mutex_` synchronization contract as other Gate diagnostics/state; kept `JournaledGateReason` under `mutex_`, not converted to atomic. It is written as part of the same critical section as the corresponding state transition/rejection; read returns a synchronized snapshot of the latest diagnostic write. It is not a per-thread result channel.

### Classification

- **Supported concurrent calls**: any combination of `enqueue_production`, `enqueue_simulation`, `update_evidence`, `claim`, `try_commit_call`, `call_returned`, `mark_call_unknown`, `abort_before_call`, `kill`, `snapshot`, `permit`, `kill_active`, `last_reason` on a shared `JournaledDispatchGate`.
- **Explicitly not supported**: concurrent destruction/move of Gate (copy deleted; mutex makes move unavailable), concurrent use of `LocalSimVenue`/`LocalSimJournaledRuntime` mutations from multiple threads, foreign-thread calls to owner-only `LocalAdapterSession` methods (including `ingress_snapshot`), single-writer `CoreLoop` multi-thread writes.
- **Confirmed defect**: `last_reason_` data race in baseline four paths (plus `enqueue_production`).
- **Candidate/adjacent finding**: `LocalAdapterSession::ingress_snapshot()` lacked owner enforcement while reading non-atomic `LocalIngressTracker` state; foreign-thread misuse would race with owner updates. Fixed by enforcing the existing owner contract.
- **Reviewed and cleared**: all other members of Gate; JournalWorker/Coordinator/Admission/BoundedQueue/WorkSignal/LocalDispatchGate/LocalViewBridge snapshots and stop/join paths; value-only evidence/fence structs; permit state machine.

## 3. Reproduction evidence (Phase B)

- Minimal concurrent probe `project03/tests/r4_gate_tsan_probe.cpp` covers production reject vs `last_reason`/`snapshot`, all four simulation precheck reject classes, enqueue/kill, reject/evidence-update, reject/claim/commit, and mixed enqueue/claim/commit/snapshot. It has bounded loops and explicit start barriers (no sleep-based correctness).
- Local environment: Windows/MSVC 19.44; no local Linux/WSL distro; MSVC provides no ThreadSanitizer. ASan is not used as proof of race absence.
- **Real TSan red/green evidence**: `.github/workflows/ci.yml` job `linux-tsan-gate` compiles the focused probe with `g++ -std=c++20 -fsanitize=thread`:
  - baseline step compiles `5fcc3a2` `journaled_dispatch_gate.cpp`; run **passed as expected failure** (nonzero + `WARNING: ThreadSanitizer: data race`);
  - fixed step compiles current `journaled_dispatch_gate.cpp`; run **passed cleanly**.
  - CI job URL: `https://github.com/wangwangscodeheart/HFT-Market-Making-Execution-Infrastructure/actions/runs/49819454485/job/153497539838` (run `49819454485`).
- Baseline functional stress on Windows (`p03_tests` new cases + probe) passed with assertions; this is expected for a race on a small enum and is not evidence of correctness. TSan is the red/green reproduction evidence.

## 4. Fix and synchronization choice (Phase C)

Changes in `project03/src/journaled_dispatch_gate.cpp`:

- `enqueue_production()`: acquire `std::lock_guard lock(mutex_);` before writing `last_reason_`. Return remains `Error::Blocked`, `ProductionCertificateUnavailable`, no permit.
- `enqueue_simulation()`: move the existing `std::lock_guard lock(mutex_);` to the top of the function so all precheck branches, kill/fault/open checks, identity/duplicate/capacity checks, slot insertion and `last_reason_` writes share one critical section. No second lock, no nested lock, no changed branch order or authorization rules, no changed capacity/resource budget, no new lock ordering. Success path still acquires `mutex_` exactly once (not twice).
- `last_reason_` stays a plain enum guarded by `mutex_`. **Why not atomic**: most writers/readers already required `mutex_`; a separate/relaxed atomic would split the diagnostic from Gate state synchronization and introduce a mixed synchronization model for no meaningful benefit on this non-hot correctness path. Keeping the existing mutex preserves single linearization domain and simpler reasoning; the added cost is one uncontended lock on previously unsynchronized rejection paths only.
- Adjacent fix: `LocalAdapterSession::ingress_snapshot()` now calls `require_owner()` before reading owner-mutated `ingress_`, consistent with `pending_outcomes()`/`retained_reports()`; `gate_snapshot()`/`wake_snapshot()` remain thread-safe through their internal locks.

All Gate members final access rules:

| Member | Access rule after fix |
|---|---|
| `config_` | Immutable after construction (copy/assign deleted); read inside/outside lock is race-free |
| `mutex_` | Single synchronization object; every public operation acquires it once |
| `slots_` | Only under `mutex_` (enqueue insert/duplicate scan, find/claim/commit, kill abort/unknown, snapshot/permit reads) |
| `count_` | Only under `mutex_` (insert, duplicate/capacity checks, snapshot/kill counts) |
| `open_` | Constructor init before publication; thereafter only under `mutex_` (evidence update, eligibility, kill, enqueue check, snapshot) |
| `kill_active_` | Only under `mutex_` (kill, evidence update, enqueue/claim/eligibility checks, `kill_active()`, snapshot) |
| `journal_faulted_` | Only under `mutex_` (evidence update fault path, enqueue/eligibility checks, snapshot) |
| `epoch_` | Set in constructor from config; immutable after publication; read under `mutex_` in `snapshot()` |
| `journal_` | Only under `mutex_` (evidence update write, eligibility check) |
| `recovery_` | Only under `mutex_` (evidence update write, eligibility check, snapshot copy) |
| `evidence_present_` | Only under `mutex_` (evidence update set, eligibility check) |
| `last_reason_` | After fix, all reads/writes under `mutex_` (enqueue production/simulation all branches, evidence update, claim, commit, return, unknown, abort, kill, `last_reason()`) |

`fence_valid()` / `fence_equal_impl()` helpers touch no shared state.

Operation linearization summary: `enqueue_production` = lock acquisition at entry, always Blocked/ProductionCertificateUnavailable; `enqueue_simulation` = one critical section across prechecks + identity/duplicate/capacity + slot insert + count + diagnostic; `update_evidence` = critical section updates journal/recovery/evidence and may call `kill_locked()`; `claim`/`try_commit_call`/`call_returned`/`mark_call_unknown`/`abort_before_call` = per-slot transitions under critical section; `kill` = critical section closes gate, aborts Queued/Claimed, marks CallCommitted unknown; `snapshot`/`permit`/`kill_active`/`last_reason` = critical-section read copies.

## 5. Related-module concurrency audit (Phase D)

Reviewed bounded call chain: JournaledDispatchGate, journal coordinator/worker/admission/queue/work-signal/file-sink, LocalDispatchGate, LocalCriticalInbox, LocalAdapterSession/LocalIngressTracker/LocalViewBridge, LocalSimVenue/LocalSimJournaledRuntime, kill switch, certificate/recovery evidence and fences, permit state machine, snapshots/monitoring queries.

| Area | Finding | Disposition |
|---|---|---|
| `JournaledDispatchGate` | Confirmed `last_reason_` race in production + 4 simulation precheck branches; all other members already mutex-guarded | Fixed + tests + TSan red/green |
| `LocalAdapterSession::ingress_snapshot` | Public const snapshot combined worker-written atomics with owner-mutated non-atomic `ingress_`; no owner guard unlike other owner-only accessors -> foreign-thread data race possible | Fixed with `require_owner()`; regression test added |
| `LocalAdapterSession` two-context paths | Owner methods enforce owner; worker only venue/queues/atomics/gate; `gate_`, queues, inbox, WorkSignal internally synchronized; stop/join order safe | Clear, no change |
| `LocalDispatchGate` | All mutations/queries under one mutex; config immutable; heartbeat/close/epoch under lock | Clear, no change |
| `LocalViewBridge` | Queues/WorkSignal mutex; stats/state atomics; `close()` serialized by join_mutex; join before destruction | Clear, no change |
| `LocalSimJournaledRuntime` / `LocalSimVenue` | Single-owner runtime/venue; no concurrent mutation contract; `gate_snapshot()`/`coordinator_snapshot()` forward to internally locked objects; `query()`/mutations are owner-only | Documented contract; no architecture change |
| `JournalCoordinator` | All public methods serialize through impl mutex; snapshot reads worker snapshot under worker lock; lock order coordinator->worker->admission->queue, no reverse path | Clear, no change |
| `JournalWorker` | `state_`, counters, boundaries, fault/exception under `state_mutex_`; stop lifecycle under `stop_mutex_`; `admission_`/`wake_` self-locked; `observed_` atomic; file/writer worker-owned and closed after join | Clear, no change |
| `JournalAdmissionQueue` / `BoundedQueue` / `WorkSignal` | All shared fields under internal mutex; queue close/drain invariants preserved | Clear, no change |
| `JournalFile` / `JournalWriter` / `JournalFileSink` | No internal mutex by design; exclusive worker-thread ownership; `close()` only after worker join | Clear under contract |
| Journal/Recovery evidence, `CertificateEvidenceFence`, `Candidate` | Value/copy contracts; gate copies under mutex; no shared mutable producer state | Clear, no change |
| Kill/claim/commit/permit state machine | All transitions under gate mutex; concurrent claim/kill and commit/kill tests confirm documented linearization (`AbortedBeforeCall` or `CallCommitted + unknown_after_commit`) | Clear, verified |
| Test harness observation | Existing `JOURNAL_COORDINATOR_concurrent_snapshot_during_submit` calls `CHECK` from a helper thread, incrementing non-atomic test-only assertion counter; production binaries unaffected; not modified in this patch to keep scope minimal | Documented test-only note (not a delivery-module defect) |

No core architecture/business-contract change was required. No real CTP/send path/certificate authority changes.

## 6. Regression test matrix (Phase F)

New test cases in `project03/tests/r4_gate_concurrency_tests.cpp` (6), one added in `local_adapter_tests.cpp`, plus standalone `r4_gate_tsan_probe.cpp` / `R4_GATE_concurrency_tsan_probe` CTest:

| Scenario | Test / result |
|---|---|
| Production rejected always Blocked, no permit, closed state preserved; concurrent `last_reason`/`snapshot` | `R4_GATE_concurrency_production_reject_and_reason_read`, `R4_GATE_boundary_capacity_duplicate_unknown_and_valid_flow` — PASS |
| Wrong endpoint => WrongEnvironment; invalid shape/trust/simulation_only/bad fact => InvalidInput; wrong profile/session => WrongEnvironment; concurrent readers | `R4_GATE_concurrency_simulation_precheck_rejections` — PASS |
| Concurrent kill/enqueue state machine; kill aborts queued permits; no corruption | `R4_GATE_concurrency_kill_enqueue_and_evidence_updates` — PASS |
| Concurrent reject vs update_evidence (valid and wrong identity fault) | `R4_GATE_concurrency_kill_enqueue_and_evidence_updates` — PASS |
| Concurrent reject vs claim/try_commit/call_returned; permit queries and snapshot invariants | `R4_GATE_concurrency_claim_commit_and_permit_queries` — PASS |
| Concurrent claim vs kill (96 iterations) and commit vs kill (96 iterations), original linearization preserved | `R4_GATE_concurrency_claim_commit_and_permit_queries` — PASS |
| Mixed valid enqueue/handoff claim/commit/return + evidence updates + snapshot/last_reason reader; snapshot consistency | `R4_GATE_concurrency_snapshot_consistency_and_mixed_flow` — PASS |
| Capacity exhaustion preserves slot count/state; duplicate permit rejection; UnknownSend/unknown_after_commit not wrongly reset; valid LocalSim gate flow | `R4_GATE_boundary_capacity_duplicate_unknown_and_valid_flow` — PASS |
| Valid LocalSim full runtime order/fill/cancel/replay flow | Existing `R4_localsim_full_order_fill_position_and_replay` + full suite — PASS |
| Owner-only ingress snapshot guard while gate snapshot remains shared-safe | `ADAPTER_ingress_snapshot_requires_owner_while_gate_snapshot_is_shared_safe` — PASS |
| Focused concurrency probe under normal and TSan builds | `R4_GATE_concurrency_tsan_probe` — PASS; Windows probe repeated 20x PASS; Linux TSan baseline RED / fixed GREEN |

Tests use explicit barriers, bounded loops, bounded wait deadlines, join all threads, avoid sleep as correctness proof, and do not require global `last_reason()` to equal a particular call's `Decision.reason` under concurrency.

## 7. Sanitizer coverage (Phase G/J)

- **MSVC ASan (RelWithDebInfo, `/fsanitize=address /Zi`, `/INCREMENTAL:NO`, `ASAN_OPTIONS=abort_on_error=1`)**: full CTest **771/771 PASS**, zero ASan markers.
- **ThreadSanitizer**: real Linux CI job `linux-tsan-gate` on `ubuntu-latest` with `g++ -std=c++20 -O1 -g -fsanitize=thread -fno-omit-frame-pointer -pthread`:
  - baseline gate source `5fcc3a2` -> race reproduced;
  - fixed gate source -> clean.
  - Scope is `journaled_dispatch_gate.cpp` + `types.cpp` + `r4_gate_tsan_probe.cpp` only (the full project uses Win32 journal file APIs and is Windows/MSVC-only). Local Windows environment has no TSan and no Linux/WSL distro, so local TSan was unavailable; CI supplies the real TSan run.
  - Full-project TSan on every module is **not verified**; no claim of whole-system race freedom.

## 8. Verification matrix

Local environment: Windows 11 Home 10.0.26300, Intel Core i7-14650HX (16C/24T), MSVC 19.44.35228, CMake 4.4.2, Release `/O2 /Ob2 /DNDEBUG`, `/W4 /WX` zero C/C++ warnings; MSBuild only emitted existing MSB8029 temp-dir / ASan LNK4300 notes.

| Configuration / suite | Result |
|---|---|
| MSVC Debug full CTest (fresh out-of-tree) | **771/771 PASS** |
| MSVC Release full CTest (fresh out-of-tree) | **771/771 PASS** |
| MSVC ASan full CTest (fresh out-of-tree) | **771/771 PASS**, 0 ASan markers |
| Release R4/GATE/LOCALSIM/DISPATCH targeted | **41/41 PASS** (includes 6 new gate cases + TSan probe executable) |
| Release Coordinator/Worker/Journal targeted | **176/176 PASS** |
| Release Replay/Recovery/R3 targeted | **104/104 PASS** |
| Release Adapter/Runtime/LocalSim targeted | **65/65 PASS** |
| Debug/ASan new targeted cases | **8/8 PASS** each |
| Release Demo fresh journal | PASS (`replay_status=2`, `failure=0`, gate 3/3 returned) |
| Release Stress 512 (3 rounds) | 0 failures each; elapsed 3.08/3.15/2.95s; order P50 991.4/985.2/975.0µs, P99 1751.4/1827.7/1757.4µs |
| Release concurrency probe repeats | 20/20 PASS |
| Windows CI (`windows-msvc`) on source fix commit | PASS (Debug/Release build+CTest + Release Demo) |
| Linux TSan CI (`linux-tsan-gate`) on source fix commit | PASS (baseline race red, fixed green) |

Raw logs are kept locally under `project03/evidence-local/2026-12-16-concurrency-hardening/` (gitignored, not committed). Machine-readable summary: `project03/docs/acceptance/2026-12-16-concurrency-hardening-evidence.json`.

## 9. Performance impact (Phase H)

Method: standalone `p03_gate_concurrency_benchmark` (Release `/O2 /Ob2 /DNDEBUG`, `/W4 /WX`), alternating 5 rounds each for baseline (clean build of `5fcc3a2` gate source) and fixed (fresh Release build), same host/session, per-call `steady_clock` timing included, percentile index `floor(p*n)` clamped to `n-1`, no CPU affinity/power changes. Historical performance caveats still apply: P-Core/E-Core placement, background CPU/disk, Windows timer quantization (~15.6ms) and adverse OS scheduling samples; no full isolated stability study was repeated. Binary SHA-256: baseline `6706c8f8...361752c`, fixed `5fae0503...1b9708ca`.

| Metric (samples) | Baseline median P50 / P99 / throughput | Fixed median P50 / P99 / throughput | Notable adverse max (base/fixed) |
|---|---:|---:|---:|
| Valid LocalSim enqueue (8192) | 400 / 800 ns / 1.971M/s | 400 / 700 ns / 2.068M/s | 41.8 / 103.8µs |
| Production reject (200k) | 0 / 100 ns / 34.33M/s | 0 / 100 ns / 23.91M/s | 31.2 / 19.4µs |
| Simulation precheck reject (200k) | 0 / 100 ns / 22.08M/s | 0 / 100 ns / 18.43M/s | 27.6 / 73.4µs |
| `last_reason` query (200k) | 0 / 100 ns / 24.66M/s | 0 / 100 ns / 23.75M/s | 16.6 / 48.7µs |
| `claim` (8192) | 100 / 300 ns / 6.95M/s | 100 / 400 ns / 6.39M/s | 13.1 / 22.0µs |
| `try_commit_call` (8192) | 100 / 300 ns / 6.41M/s | 100 / 300 ns / 6.25M/s | 13.0 / 39.9µs |
| Concurrent diagnostic+precheck reject (2×200k) | P50 0 / P99 100 ns / 11.22M/s | P50 100 / P99 300 ns / 8.32M/s | 22.7 / 249.5µs |
| Concurrent diagnostic reason query (200k) | P50 100 / P99 100 ns / 11.22M/s | P50 0 / P99 1600 ns / 8.32M/s | 28.5 / 299.4µs |
| Concurrent claim (4096) | P50 100 / P99 500 ns / 385.8k/s | P50 100 / P99 400 ns / 401.9k/s | 39.5 / 14.7µs |
| Concurrent `try_commit_call` (4096) | P50 100 / P99 300 ns / 385.8k/s | P50 100 / P99 300 ns / 401.9k/s | 8.3 / 2.5µs |
| Concurrent diagnostic during commit (200k) | P50 0 / P99 100 ns / 18.84M/s | P50 0 / P99 100 ns / 19.62M/s | 199.7 / 36.7µs |
| Timer overhead (20k) | P50 0 / P99 100 ns | P50 0 / P99 100 ns | — |

Findings:

- **Success path lock count unchanged**: valid LocalSim enqueue acquires `mutex_` once before and after; throughput/P50 show no regression (+4.9% median throughput is within run noise).
- **Rejection paths now synchronize**: production reject and simulation precheck reject add one uncontended `mutex_` acquisition; absolute throughput medians drop from ~29ns to ~42ns/op and ~45ns to ~54ns/op (still tens of nanoseconds, correctness priority). QPC 100ns resolution makes per-call P50 0ns; aggregate throughput is the meaningful indicator.
- **Concurrent diagnostic + rejection**: both threads now share the same mutex; measured lock contention appears (reason-query P99 1.6µs, worst max ~299µs adverse sample) versus baseline's unlocked writer. This is the expected correctness trade-off; no hot business/success path added locks.
- **Claim/commit and concurrent diagnostic-during-commit**: same lock counts as baseline; medians within run noise.
- **Full LocalSim chain smoke**: Release demo `bench_core_step` P50 0.5µs, `bench_journaled_order` P50 982.3µs (baseline same run 980.1µs), `bench_flush_total` P50 641.3µs (baseline 640.7µs), Gate segments P50 <1µs; Stress 512 3 rounds 0 failures, elapsed 2.95–3.15s (baseline 2.95s), order P50 ~975–991µs (baseline 988.9µs), P99 1.75–1.83ms (baseline 1.56ms, within documented variability/adverse samples).

## 10. Accepted limits and unverified items

- **Full-project TSan not performed**: repository product includes Windows-only Win32 file I/O; TSan coverage is the focused Linux gate probe only. Other modules were audited statically and by contract/regression tests, not full TSan.
- Local Windows environment has no TSan; WSL has no installed Linux distribution. TSan was executed via real Linux GitHub Actions CI.
- No real CTP SDK, no live account/login/market/order path, no valid production `RecoveryCertificate`, no production gate opening, no trusted external reconciliation.
- Physical power-loss/torn-write proofs, days/weeks production soak, hard real-time/SLA, and production end-to-end latency remain unverified (V1.0/R5 scope).
- Historical performance reports (`PERFORMANCE.md`, `PERFORMANCE_STABILITY_REPORT.md`) and prior acceptance JSONs are preserved unchanged; this patch does not overwrite historical data or create new performance SLAs.
- Test-only observation: existing coordinator concurrency test increments non-atomic test assertion counter from a helper thread; not part of production delivery and not modified in this patch.

## 11. Final source, CI and tag

- Base: `5fcc3a24a0a92196cf1a491e2fb3db68d3b6faf7`
- Source/test fix commit: `206a07345f9cf3bc8d5589c213dc6b12f76f5824` (`fix: synchronize journaled dispatch gate diagnostic state`)
- Source-fix commit CI: `https://github.com/wangwangscodeheart/HFT-Market-Making-Execution-Infrastructure/actions/runs/49819454485` — `windows-msvc` PASS, `linux-tsan-gate` PASS.
- Final delivery commit includes documentation/evidence only; its CI is verified after push and recorded in the annotated patch tag/final delivery summary.
- Annotated patch tag: `project03-v0.9.2-hardened` (historical tags untouched; no force push/history rewrite).
- Final patch conclusion: **FINAL PATCH PASS — PROJECT 03 SEALED** (post-freeze concurrency correctness patch scope). Overall V0.9 remains **CONDITIONAL PASS** within the simulated LocalSim boundary.
