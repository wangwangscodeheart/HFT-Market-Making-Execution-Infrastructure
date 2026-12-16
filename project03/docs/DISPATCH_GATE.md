# Dispatch Gate

## Purpose

`JournaledDispatchGate` (R4) is the safety send door between the durable core and the external venue. It guarantees that nothing is sent unless the journal durable/ACK and decision-durable boundaries are satisfied, and it serializes all mutation under a single mutex.

## Fail-closed checks (every claim / commit)

- Journal `acknowledged_sequence`, `durable_sequence`, and `last_decision_boundary` are re-checked; missing ACK / not durable / decision not durable => reject.
- `RecoveryEpoch`, `LossGeneration`, `LatchVersion`, `EvidenceFence` must match; mismatch => fail-closed.
- Journal fault, worker not running, expired/repeated/full capacity => fail-closed.
- Risk/OMS/Journal rejection => no send.

## Kill / Claim / Commit linearization

All of `enqueue`, `claim`, `commit`, `Kill` are linearized under one mutex:

- Kill before claim: queued/claimed permits abort and never reach an external call.
- Claim after Kill: commit fails.
- Commit after Kill: does not revoke an in-flight external call; marks `unknown_after_commit`, no automatic retry.
- Duplicate claim/commit: the permit state machine rejects a second use; at most one external call per permit.
- `UnknownSend` / unknown commit: `mark_call_unknown` retains in-flight/unknown state, no automatic retry; `call_returned` records the result.

## Authorization

- Production `JournaledDispatchGate` endpoint is **permanently closed** without a valid `RecoveryCertificate`.
- `Candidate`, FakeSource, or a caller boolean cannot forge production trust.
- `enqueue_production` always returns `ProductionCertificateUnavailable`; `production_certificate_valid` is not used to open production.
- `SimulationDispatchAuthorization` accepts only the LocalSim endpoint + profile/session `p03.localsim.v1`; `production_trust=true`, `simulation_only=false`, or wrong environment/profile/session are rejected; CTP production is refused.
- Simulation authorization does not bypass Kill/Latch, Journal ACK/durable, EvidenceFence, or Risk/OMS.

## Capacity

- Fixed 64-slot gate; no new threads; no unbounded containers; OOM cannot produce a successful `Candidate`/gate authorization.

## Diagnostic synchronization and snapshot contract

- `enqueue_production()` and the complete `enqueue_simulation()` path (validation, identity, duplicate, capacity, slot insertion, diagnostic update) execute under the same single `mutex_` critical section as `update_evidence`, `claim`, `try_commit_call`, `call_returned`, `mark_call_unknown`, `abort_before_call` and `kill`.
- `last_reason_` is shared diagnostic state synchronized by the same `mutex_`; it is not an atomic/reporting side channel. Under concurrent calls, `last_reason()` may be overwritten by another operation and is not guaranteed to equal the `JournaledGateDecision.reason` of a particular caller. `JournaledGateDecision.reason` is the per-call result; `last_reason()` returns the latest synchronized diagnostic write.
- The Gate linearization point for every public operation is its `mutex_` critical section. Concurrent const queries (`snapshot`, `permit`, `kill_active`, `last_reason`) observe a consistent value at their own lock acquisition.
- `config_` is immutable after construction; reject priority (endpoint/shape/profile/session before kill/fault/open checks) is unchanged by synchronization.
