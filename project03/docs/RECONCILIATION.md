# Reconciliation

## Purpose

Reconciliation (R3) compares the system's internal books (OMS, trades, positions, funds) against external evidence to detect economic divergence. V0.9 reconciliation uses **controlled/simulated external evidence only** (`FakeSource`); there is no connection to a real exchange, clearinghouse, or custodian.

## Components

| Component | Role |
|---|---|
| `r3_external_fact_reader` | Reads external evidence facts (orders, trades, positions, funds) from a declared source profile |
| `r3_external_evidence` | Evidence envelopes with source, epoch, session, and coverage declarations |
| `r3_reconciliation_engine` | Pure comparison engine producing `ReconciliationResult` per economic key |
| `r3_certificate_candidate` | `Candidate` shape for identity/certificate evaluation (not an authorization) |
| `r3_integration` | Wires recovery evidence + reconciliation + dispatch gate |

## Contracts

- Economic dedup key = account + trading day + exchange + declared trade range + `trade_id`. Push/query channel and `queryId` are **not** part of the key.
- Same key + same content = idempotent; same key + different content retains the original record, isolates the new content, and halts new intake.
- Different `trade_id` with identical price/qty cannot be merged.
- A valid unique trade that would push booked quantity `B` above `Q` is recorded as `LedgerDisposition::Exception` (X) under the same dedup index; X participates in conservative exposure and funds demand, never stuffed into normal `B`.
- `Candidate` is pure judgment: it is **not** dispatch authorization and cannot forge production trust.

## Scope

- No real external account/order/trade/position/funds reconciliation in V0.9.
- `RecoveryCertificate`, trusted identity, Generation/Audit authority are V1.0/R5 scope.
