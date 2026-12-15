# Roadmap

## V0.9 (current, delivered)

C++20 simulated trading system: deterministic `CoreLoop`, OMS/Risk/four-bucket position/funds, append-only journal, conditional internal crash recovery, simulated external reconciliation, fail-closed dispatch gate, `LocalSim` closed-loop business cycle, runnable Demo/Benchmark/Stress, initial performance baseline. Conditional pass; no real CTP/production capability.

## V1.0 (not authorized / not implemented)

The following are **future scope**, explicitly not part of V0.9 and not implemented:

1. Real CTP SDK (structs, `thosttraderapi_se.dll`/`thostmduserapi_se.dll`, version, license, x64 target, debug/release libraries).
2. Test environment: simulator counter address, broker ID, investor account, AuthCode/AppID, front address, trading calendar, contract list, settlement/query permissions — independent authorization, not reusing production accounts.
3. Read-only query validation: order/trade/position/funds real response samples, paging/missing/empty results, disconnect/reconnect, session/trading-day boundaries.
4. External coverage protocol: shared watermark / query boundary / atomic snapshot confirmation; `NeedsReview` when unprovable.
5. Trusted identity and Generation: account/environment/session/WriterEpoch/RunId/RecoveryEpoch/LossGeneration/LatchVersion as authoritative, monotonically persisted sources.
6. Valid `RecoveryCertificate`: type, issuer, controlled storage/signature/revocation/expiry, independent verification; never forged by `Candidate`/Fake/boolean.
7. Production `JournaledDispatchGate`: real certificate verification, journal ACK/durable, Kill/Latch, external evidence, pre-send re-verification; real send is R5 independent authorization.
8. Verification: real CTP read-only integration test, TSan/equivalent concurrency validation, power loss/torn write, soak, performance SLA, independent security review.

## Governance rule

No new production functionality is added without explicit user confirmation. ADRs and approved contracts are not modified silently; changes require impact evidence and user confirmation for major direction.
