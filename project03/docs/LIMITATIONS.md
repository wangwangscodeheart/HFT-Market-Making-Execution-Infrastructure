# Limitations

## V0.9 is a simulated trading system, not production

- **No real CTP**: no CTP SDK, no `TraderAPI`/`MdAPI`, no account login, no real market data, no real order entry/cancel. `SdkUnavailable` retained.
- **No trusted `RecoveryCertificate`**: production `JournaledDispatchGate` endpoint permanently closed; `Candidate` is not an authorization.
- **No real external reconciliation**: external evidence is `FakeSource`/controlled simulation; no real account/order/trade/position/funds against real statements.
- **No `EmergencyCancel` special path** (ADR008): cancel is handled inside the same gate; kill blocks new orders; no expanded special privilege.
- **No physical power-loss / TSan / long soak / production SLA**: process termination is not power loss; ASan covers normal-exit paths only; strong-kill producer does not pass the exit preconditions check.
- **Short-term performance baselines only**: journaled orders still perform 4 real `FlushFileBuffers` per order; no end-to-end low-latency SLA declared.

## State boundaries

- `ReplayResult`, `Candidate`, `ReadyPaused` do not equal external trading facts or live-send permission.
- Default demo journal is not auto-cleaned (use `--journal <path>`).
- `PositionAnchor` is a startup fixture baseline; no anchor reload/snapshot restore.

## P2/P3 open items (V1.0 scope)

- Real CTP SDK / test counter / query / send / account login / external coverage protocol.
- Valid `RecoveryCertificate`, trusted identity, Generation/Audit authority.
- `EmergencyCancel` ADR008 special path.
- TSan / power loss / soak / production SLA verification.
- Hot-path allocation counting, per-ACK wakeup decomposition, context-switch counts.
