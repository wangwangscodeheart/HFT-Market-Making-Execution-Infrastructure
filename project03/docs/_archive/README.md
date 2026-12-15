# Archived documentation

This directory holds superseded historical working material from the V0.9 development cycle. It is preserved for traceability and is **not** part of the current engineering baseline.

## Contents

- `ROUND*.md` — iterative per-round working notes (ROUND01–ROUND67) captured during implementation. Superseded by `docs/ARCHITECTURE.md`, `docs/JOURNAL_AND_RECOVERY.md`, `docs/DISPATCH_GATE.md`, `docs/RECONCILIATION.md`, `docs/PERFORMANCE.md`, `docs/TESTING.md`, `docs/LIMITATIONS.md`.
- `M1A_*`, `M1B_*`, `M1C_*` — milestone acceptance and gap reports from earlier milestones. Superseded by `docs/DELIVERY_REPORT.md`.
- `M1D_*` — phase and contract reports (R1–R4). Contract substance is consolidated into the formal docs above; these originals are kept for audit traceability.
- `PROJECT03_V09_FINAL_DELIVERY_REPORT.md`, `PROJECT03_V09_FINAL_HARDENING_REPORT.md` — consolidated into `docs/DELIVERY_REPORT.md`.
- `CORE_*_PROBE*`, `ENGINEERING_RECOVERY_AUDIT*.md`, `PUBLISHED_EVIDENCE_*.json/.md`, `PROJECT_STATUS_*.md`, and miscellaneous reviews — historical scratch/evidence material.

## Rule

Nothing here represents current-version test results or production capability. Current claims live in `docs/DELIVERY_REPORT.md`, `docs/PERFORMANCE.md`, and `docs/TESTING.md`, backed by a clean rebuild. Do not treat historical results as V0.9 evidence.

## Recovery

The complete pre-cleanup repository (including all documents above in their original locations) is preserved on the git branch `archive/pre-repository-cleanup-2026-12-15`, which is also pushed to the remote origin. Historical files can be restored with `git checkout archive/pre-repository-cleanup-2026-12-15 -- <path>`.
