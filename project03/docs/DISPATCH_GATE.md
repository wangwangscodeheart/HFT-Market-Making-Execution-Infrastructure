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
