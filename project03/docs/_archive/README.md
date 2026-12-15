# Historical archive index

This directory keeps only a historical document index. The superseded development-round and milestone documents themselves have been removed from the formal `main` branch; they remain fully recoverable from the immutable pre-cleanup archive branch and from git history.

## Archive source

- Archive branch: `archive/pre-repository-cleanup-2026-12-15` (pushed to `origin`).
- Original baseline commit SHA: `bbd75cfaa18e8f46ed3d4c4f868d1b7276aaddf1` (`bbd75cf`, the `main` commit before cleanup).
- Original location of every file listed below: `project03/docs/<filename>` on that branch/commit.
- Current formal baseline: `project03/docs/ARCHITECTURE.md`, `BUSINESS_INVARIANTS.md`, `JOURNAL_AND_RECOVERY.md`, `RECONCILIATION.md`, `DISPATCH_GATE.md`, `PERFORMANCE.md`, `TESTING.md`, `LIMITATIONS.md`, `ROADMAP.md`, `DELIVERY_REPORT.md`, `adr/ADR001-ADR010.md`, `architecture/V1.1-approved.md`, `REPOSITORY_CLEANUP_REPORT.md`.

## Recovery

```powershell
# Fetch the archive branch if it is not present locally
git fetch origin archive/pre-repository-cleanup-2026-12-15

# List all archived documents
git ls-tree --name-only archive/pre-repository-cleanup-2026-12-15:project03/docs

# Restore one document into the working tree (example)
git checkout archive/pre-repository-cleanup-2026-12-15 -- project03/docs/HEARTBEAT_GATE_ROUND67.md

# Read one document without checking it out
git show archive/pre-repository-cleanup-2026-12-15:project03/docs/HEARTBEAT_GATE_ROUND67.md
```

The same files are also reachable directly from commit `bbd75cfaa18e8f46ed3d4c4f868d1b7276aaddf1` using the same `git show` / `git checkout` syntax.

## Contents and rules

- Iterative round notes (`ROUNDxx`), M1A/M1B/M1C/M1D phase and acceptance reports, historical final delivery/hardening reports, probe/audit notes, and published evidence snapshots. They document the development history only.
- Nothing listed here is a current-version verification result or production capability claim. Current claims live in the formal docs above and are backed by a clean rebuild.
- This index file is the only file retained under `docs/_archive/` on `main`.

## Archived file inventory (172 files)

Original path for every entry: `project03/docs/<filename>`.

| Original filename | | Original filename | |
|---|---|---|---|
| `ADAPTER_CANCEL_ROUND60.md` | | `ADAPTER_FILL_ROUND63.md` | |
| `ADAPTER_RETRY_ROUND59.md` | | `ADAPTER_SESSION_ROUND58.md` | |
| `ADMISSION_ROUND08.md` | | `ATTEMPT_PREVIEW_ROUND51.md` | |
| `ATTEMPT_REPLAY_ROUND50.md` | | `BOUNDED_QUEUE_ROUND56.md` | |
| `BUDGET_STOP_OVERFLOW_ROUND29.md` | | `CLEANUP_PREVIEW_ROUND31.md` | |
| `CLEANUP_RESERVE_ROUND30.md` | | `CLIENT_ORDER_ROUND11.md` | |
| `CORE_ALLOCATION_PROBE_2026-12-03.md` | | `CORE_ATTRIBUTION_2026-12-04.md` | |
| `CORE_PATH_BASELINE_2026-12-02.md` | | `CORE_PERFORMANCE_PHASE_2026-12-04.md` | |
| `CORE_STEP_BASELINE_ROUND44.md` | | `COVERAGE_LOOKUP_ROUND47.md` | |
| `DIRECTION_REVIEW_2026-11-08.md` | | `ENGINEERING_RECOVERY_AUDIT_2026-11-30.md` | |
| `EVIDENCE_INBOX_ROUND27.md` | | `FEED_PREVIEW_ROUND55.md` | |
| `FUNDS_PAIRED_ROUND48.md` | | `HEARTBEAT_GATE_ROUND67.md` | |
| `HELD_DEDUP_ROUND36.md` | | `HELD_INBOX_ROUND35.md` | |
| `IDENTITY_SCOPE_ROUND06.md` | | `INPUT_SEQUENCE_REVIEW.md` | |
| `INPUT_TRANSACTION_ROUND07.md` | | `INVENTORY_PREVIEW_ROUND40.md` | |
| `INVENTORY_SIZING_ROUND37.md` | | `JOURNAL_FACTS_ROUND09.md` | |
| `LATE_KILL_ROUND32.md` | | `LEARNING.md` | |
| `LEDGER_AGGREGATION_ROUND46.md` | | `LIFECYCLE_FACTS_ROUND10.md` | |
| `LOCAL_DELIVERY_ROUND15.md` | | `LOCAL_GATE_ROUND57.md` | |
| `LOCAL_MSVC_ROUND03.md` | | `LOCAL_QUOTE_RUNNER_ROUND21.md` | |
| `LOCAL_REPLAY_ROUND16.md` | | `LOCAL_REPLAY_UI_ROUND17.md` | |
| `LOCALSIM_ROUND14.md` | | `M1A_ACCEPTANCE.md` | |
| `M1A_CONTRACT_EVIDENCE_2026-12-01.md` | | `M1A_CURRENT_GAPS.md` | |
| `M1A_CURRENT_TEST_MATRIX.md` | | `M1A_LOCAL_VERIFICATION_ROUND13.md` | |
| `M1A_SCOPE.md` | | `M1A_TEST_MATRIX.md` | |
| `M1B_ACCEPTANCE.md` | | `M1B_LOCAL_GATE_REVIEW.md` | |
| `M1C_ACCEPTANCE.md` | | `M1C_FINAL_ACCEPTANCE.md` | |
| `M1C_INGRESS_SEQUENCE_2026-12-04.md` | | `M1C_WORKER_LIFECYCLE_2026-12-04.md` | |
| `M1C_WORKER_LIFECYCLE_ACCEPTANCE_2026-12-04.md` | | `M1D_JOURNAL_FORMAT.md` | |
| `M1D_PHASE_B.md` | | `M1D_PHASE_B_CONDITIONAL_FIX_REPORT.md` | |
| `M1D_PHASE_B_FINAL_ACCEPTANCE_REVIEW.md` | | `M1D_PHASE_B_FINAL_INDEPENDENT_REVIEW.md` | |
| `M1D_PHASE_B_REPAIR_REPORT.md` | | `M1D_PHASE_C_ARCHITECTURE.md` | |
| `M1D_PHASE_C_C0_FINAL_REVIEW.md` | | `M1D_PHASE_C_C0_REPORT.md` | |
| `M1D_PHASE_C_C1_FINAL_ACCEPTANCE.md` | | `M1D_PHASE_C_C1A_DESIGN.md` | |
| `M1D_PHASE_C_C1B_FINAL_ACCEPTANCE.md` | | `M1D_PHASE_C_C1B_FINAL_REVIEW.md` | |
| `M1D_PHASE_C_C1B_R3_REPORT.md` | | `M1D_PHASE_C_C1B_REPAIR_FINAL_REPORT.md` | |
| `M1D_PHASE_C_C1B_REPORT.md` | | `M1D_PHASE_C_C1C_REPORT.md` | |
| `M1D_PHASE_C_C2_ARCHITECTURE.md` | | `M1D_PHASE_C_C2_IMPLEMENTATION_PLAN.md` | |
| `M1D_PHASE_C_C2B_B2_REPORT.md` | | `M1D_PHASE_C_C2B_B3_REPORT.md` | |
| `M1D_PHASE_C_C2B_FINAL_ACCEPTANCE.md` | | `M1D_PHASE_C_C2C_FINAL_ACCEPTANCE.md` | |
| `M1D_PHASE_C_C2C_REPORT.md` | | `M1D_PHASE_C_C2D_FINAL_ACCEPTANCE.md` | |
| `M1D_PHASE_C_C2D_REPORT.md` | | `M1D_PHASE_C_C3_ARCHITECTURE.md` | |
| `M1D_PHASE_C_C3_IMPLEMENTATION_PLAN.md` | | `M1D_PHASE_C_C3B_FINAL_ACCEPTANCE.md` | |
| `M1D_PHASE_C_C3B_REPORT.md` | | `M1D_PHASE_C_C3C_FINAL_ACCEPTANCE.md` | |
| `M1D_PHASE_C_C3C_P1_FIX_REPORT.md` | | `M1D_PHASE_C_C3C_P1_RACE_FIX_REPORT.md` | |
| `M1D_PHASE_C_C3C_REACCEPTANCE.md` | | `M1D_PHASE_C_C3C_REPORT.md` | |
| `M1D_PHASE_C_C3C_THIRD_ACCEPTANCE.md` | | `M1D_PHASE_C_C3D_CONTRACT.md` | |
| `M1D_PHASE_C_C3D_FINAL_ACCEPTANCE.md` | | `M1D_PHASE_C_C3D_P1_1_FIX_REPORT.md` | |
| `M1D_PHASE_C_C3D_P1_1_INDEPENDENT_ACCEPTANCE.md` | | `M1D_PHASE_C_C3D2_REPORT.md` | |
| `M1D_PHASE_C_C3D3_REPORT.md` | | `M1D_PHASE_C_C3D4_REPORT.md` | |
| `M1D_PHASE_C_C3E_CONTRACT.md` | | `M1D_PHASE_C_C3E_FINAL_ACCEPTANCE.md` | |
| `M1D_PHASE_C_C3E2_REPORT.md` | | `M1D_PHASE_C_C3E3_REPORT.md` | |
| `M1D_PHASE_C_C3E4_REPORT.md` | | `M1D_PHASE_C_IMPLEMENTATION_PLAN.md` | |
| `M1D_R1_READONLY_JOURNAL_SCAN_REPORT.md` | | `M1D_R2_CONDITIONAL_SEAL.md` | |
| `M1D_R2_CORESTATE_REPLAY_CONTRACT.md` | | `M1D_R2B0_BUSINESS_JOURNAL_CONTRACT.md` | |
| `M1D_R2B1_BUSINESS_CODEC_REPORT.md` | | `M1D_R2B2A_C3_FAULT_TOKEN_RACE_REVIEW.md` | |
| `M1D_R2B2A_C3_FAULT_TOKEN_TEST_FIX_REPORT.md` | | `M1D_R2B2A_FINAL_ACCEPTANCE.md` | |
| `M1D_R2B2A_JOURNAL_COORDINATOR_REPORT.md` | | `M1D_R2B2A_P2_RESULT_FIX_REPORT.md` | |
| `M1D_R2B3A_REPLAY_CONTRACT.md` | | `M1D_R2B3B_ACCEPTANCE_FIX_REPORT.md` | |
| `M1D_R2B3B_FINAL_ACCEPTANCE.md` | | `M1D_R2B3B_FORMAL_SEAL.md` | |
| `M1D_R2B3B_REPLAY_ENGINE_REPORT.md` | | `M1D_R2B4A_END_TO_END_RECOVERY_CONTRACT.md` | |
| `M1D_R2B4B_CROSS_PROCESS_RECOVERY_REPORT.md` | | `M1D_R2B4C_FINAL_ACCEPTANCE.md` | |
| `M1D_R3A_EXTERNAL_RECONCILIATION_CONTRACT.md` | | `M1D_R3B0_RECOVERY_EVIDENCE_FOUNDATION_REPORT.md` | |
| `M1D_R3B1B2_RECONCILIATION_REPORT.md` | | `M1D_R3B3_CERTIFICATE_EVIDENCE_GATE_CONTRACT.md` | |
| `M1D_R3B3AB_INTEGRATED_IMPLEMENTATION_REPORT.md` | | `M1D_R3B3CD_EXTERNAL_EVIDENCE_INTEGRATION_REPORT.md` | |
| `M1D_R4_DISPATCH_AND_LOCALSIM_INTEGRATION_REPORT.md` | | `M1D_RECOVERY_DISPATCH_DESIGN.md` | |
| `MARKET_RUNNER_ROUND54.md` | | `MARKET_STATE_ROUND53.md` | |
| `NEXT_IMPLEMENTATION_TASK_2026-11-30.md` | | `OFFLINE_BUNDLE_ROUND43.md` | |
| `OFFLINE_PREVIEW.md` | | `OWNED_RUNTIME_ROUND65.md` | |
| `OWNER_PUMP_ROUND64.md` | | `PERFORMANCE_BASELINE_PLAN_2026-11-30.md` | |
| `PLANNER_INTEGRATION_ROUND39.md` | | `PLANNER_LOTS_ROUND38.md` | |
| `POSITIVE_CASE_SOURCE.md` | | `PROJECT_STATUS_2026-11-08.md` | |
| `PROJECT03_V09_FINAL_DELIVERY_REPORT.md` | | `PROJECT03_V09_FINAL_HARDENING_REPORT.md` | |
| `PUBLISHED_EVIDENCE_2026-12-01.json` | | `PUBLISHED_EVIDENCE_2026-12-01.md` | |
| `PUBLISHED_EVIDENCE_2026-12-03.json` | | `PUBLISHED_EVIDENCE_2026-12-03.md` | |
| `QUERY_ALIGNMENT_ROUND33.md` | | `QUERY_BACKPRESSURE_ROUND34.md` | |
| `QUERY_CANCEL_TERMINAL_ROUND52.md` | | `QUERY_GAP_PREVIEW_ROUND26.md` | |
| `QUERY_PLANNER_ROUND19.md` | | `QUERY_RECOVERY_ROUND18.md` | |
| `QUEUE_SIGNAL_RUNTIME_2026-12-04.md` | | `QUOTE_EXPIRY_PREVIEW_ROUND24.md` | |
| `QUOTE_RUNNER_EXPORT_ROUND22.md` | | `QUOTE_STRATEGY_ROUND20.md` | |
| `RETRY_PREVIEW_ROUND28.md` | | `ROUTING_TIMER_ROUND23.md` | |
| `RUNNER_QUERY_ROUND25.md` | | `RUNNER_TRENDS_ROUND41.md` | |
| `RUNTIME_FAULT_ROUND62.md` | | `RUNTIME_QUOTE_ROUND66.md` | |
| `STANDARD_NORMAL_ROUND05.md` | | `STATE_COST_ROUND45.md` | |
| `STRATEGY_OWNER_ROUND12.md` | | `TRACE_REVIEW_ROUND49.md` | |
| `UI_SOURCE_SEAL_ROUND42.md` | | `UNIFIED_WAKE_ROUND61.md` | |
