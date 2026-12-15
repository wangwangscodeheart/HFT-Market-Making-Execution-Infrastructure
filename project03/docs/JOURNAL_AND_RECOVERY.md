# Journal and Recovery

## Journal format

The journal is an append-only file consisting of a Header, Recovery Marker, Business Input/Decision/StateDigest/Report batch records, boundaries, and CRCs. Records are encoded by `business_journal_codec` and written through `JournalWriter` / `JournalFile` (Win32 `FILE_FLAG_WRITE_THROUGH`).

## Durable / ACK contract

`JournalCoordinator` enforces the ordering:

1. Input batch encoded -> Admission Queue -> Worker -> File write + sync -> **Input Durable + ACK**
2. `CoreLoop::step` (single writer)
3. Decision batch encoded -> Worker -> File write + sync -> **Decision Durable** (optional `StateDigest`)

No decision becomes externally visible until the required durable prefix is acknowledged. `Durable`/`ACK` prefixes are re-checked by the dispatch gate before any claim.

## Recovery conditions

Recovery is an internal, conditionally-sealed capability with strict input preconditions:

- The Producer process has exited.
- The journal is quiescent (no concurrent writers).
- Recovery opens the journal read-only as an independent scan.

Owner ACK cannot be reconstructed from journal bytes alone; R2 sealing is conditional on these preconditions.

## Replay

1. R1 Scanner verifies the complete read-only prefix (Marker, Config, Anchor, CRC, Decision/Digest).
2. From the Marker's Config/Anchor, rebuild an isolated `CoreLoop`.
3. Replay events one by one, comparing each `StepResult`/Digest against the journal.
4. Result is `Complete` only when every event matches; otherwise the replay reports a mismatch and halts.

Crash recovery: after a real subprocess termination (`TerminateProcess`), a new process replays to `Complete`; journal bytes before/after are unchanged.

## Scope

- Physical power loss, torn writes, TSan, long soak, and production SLA are **not** verified in V0.9.
- `RecoveryCertificate` and trusted production identity are V1.0/R5 scope.
