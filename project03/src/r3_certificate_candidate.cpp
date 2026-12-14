#include "p03/r3_certificate_candidate.hpp"
#include <algorithm>
#include <exception>
#include <utility>

namespace p03 {
namespace r3 {
using namespace r3b0;
namespace {

constexpr std::size_t max_reasons = 64;

void add_reason(CertificateCandidateEvaluation& evaluation, CertificateReason reason,
                std::string field, std::string detail) {
    if (evaluation.reasons.size() >= max_reasons) return;
    evaluation.reasons.push_back(CertificateReasonFact{reason, std::move(field),
                                                       std::move(detail)});
}

bool contract_sets_match(const std::vector<InstrumentKey>& left,
                         const std::vector<InstrumentKey>& right) {
    return left == right;
}

bool valid_fence(const CertificateEvidenceFence& fence) noexcept {
    return fence.journal.valid() && fence.run.valid() && fence.day.valid() &&
        !fence.account.account.empty() && !fence.contracts.empty() &&
        fence.recovery_epoch.value != 0 && fence.source_session.valid() &&
        !fence.profile_version.empty();
}

CertificateCandidateEvaluation evaluate_impl(
    const CertificateCandidateEvaluationRequest& request) {
    CertificateCandidateEvaluation evaluation;
    evaluation.schema_version = request.schema_version;
    evaluation.candidate_id = request.candidate_id;
    evaluation.candidate_version = request.candidate_version;
    evaluation.candidate_fence = request.candidate_fence;
    evaluation.current_fence = request.current_fence;
    evaluation.synthetic_evidence = request.synthetic_evidence ||
        request.reconciliation_result.synthetic_evidence ||
        request.provenance == CertificateEvidenceProvenance::SyntheticFake ||
        request.reconciliation.external.synthetic_source ||
        (request.coverage_consistency && request.coverage_consistency->synthetic);
    evaluation.production_trust_available = false;
    evaluation.fence_matches = false;

    bool failed = false;
    bool review = false;
    bool structural_ok = true;

    const auto fail = [&](CertificateReason reason, std::string field, std::string detail) {
        add_reason(evaluation, reason, field, detail);
        failed = true;
        structural_ok = false;
    };
    const auto needs_review = [&](CertificateReason reason, std::string field,
                                  std::string detail) {
        add_reason(evaluation, reason, field, detail);
        review = true;
        structural_ok = false;
    };
    const auto note = [&](CertificateReason reason, std::string field, std::string detail) {
        add_reason(evaluation, reason, field, detail);
    };

    if (request.schema_version != evidence_schema_version) {
        fail(CertificateReason::EvidenceVersionMismatch, "schema", "unsupported schema");
    }
    if (!valid_fence(request.candidate_fence)) {
        needs_review(CertificateReason::MissingEvidence, "candidate_fence",
                     "candidate evidence fence is incomplete");
    }
    if (!valid_fence(request.current_fence)) {
        needs_review(CertificateReason::MissingEvidence, "current_fence",
                     "current evidence fence is incomplete");
    }

    // R2 internal verification.
    if (request.reconciliation_result.status == ReconciliationStatus::Failed) {
        fail(CertificateReason::R2Failed, "reconciliation", "R2/reconciliation failed");
    } else if (request.reconciliation_result.status == ReconciliationStatus::NeedsReview) {
        needs_review(CertificateReason::ReconciliationNotReconciled, "reconciliation",
                     "reconciliation is not Reconciled");
    }
    if (!request.reconciliation.internal.available) {
        if (request.reconciliation.internal.replay_status == ReplayStatus::Failed) {
            fail(CertificateReason::R2Failed, "replay.state", "R2 replay failed");
        } else {
            needs_review(CertificateReason::R2Incomplete, "replay.state",
                         "R2 state view unavailable");
        }
    }
    if (request.reconciliation.internal.replay_status != ReplayStatus::Complete) {
        if (request.reconciliation.internal.replay_status == ReplayStatus::Failed) {
            fail(CertificateReason::R2Failed, "replay.status", "R2 replay failed");
        } else {
            needs_review(CertificateReason::R2Incomplete, "replay.status",
                         "R2 replay is not Complete");
        }
    }
    if (!request.reconciliation.internal.decisions_complete ||
        !request.reconciliation.internal.digest_coverage_complete) {
        needs_review(CertificateReason::R2Incomplete, "replay.coverage",
                     "decisions/digest coverage incomplete");
    }

    // Identity.
    const auto identity_error = validate_recovery_identity(request.reconciliation.identity);
    if (identity_error != EvidenceError::None) {
        if (identity_error == EvidenceError::UntrustedSource ||
            identity_error == EvidenceError::WrongIdentity ||
            identity_error == EvidenceError::WrongTradingDay ||
            identity_error == EvidenceError::EpochRegression) {
            fail(CertificateReason::IdentityMismatch, "identity",
                 "recovery identity is invalid or mismatched");
        } else {
            needs_review(CertificateReason::MissingEvidence, "identity",
                         "recovery identity incomplete");
        }
    }
    if (request.reconciliation.identity.provenance == IdentityProvenance::TrustedProduction) {
        fail(CertificateReason::IdentityMismatch, "identity.provenance",
             "TrustedProduction is not established");
    }

    // External read/coverage.
    switch (request.reconciliation.external.status) {
    case ExternalFactReadStatus::FactsValidated:
        break;
    case ExternalFactReadStatus::Conflict:
    case ExternalFactReadStatus::InvalidEvidence:
    case ExternalFactReadStatus::ResourceFailure:
        fail(CertificateReason::Conflict, "external.status",
             "external facts conflict/invalid/resource failure");
        break;
    case ExternalFactReadStatus::Empty:
        needs_review(CertificateReason::MissingEvidence, "external.empty",
                     "empty response does not prove absence");
        break;
    case ExternalFactReadStatus::QueryFailed:
        needs_review(CertificateReason::QueryCoverageExpired, "external.status",
                     "external query failed");
        break;
    case ExternalFactReadStatus::NotQueried:
        needs_review(CertificateReason::MissingEvidence, "external.status", "query not executed");
        break;
    case ExternalFactReadStatus::Partial:
    case ExternalFactReadStatus::CoverageUnknown:
    case ExternalFactReadStatus::InvalidRequest:
        needs_review(CertificateReason::QueryCoverageExpired, "external.status",
                     "external coverage incomplete/unknown");
        break;
    }
    if (!request.reconciliation.coverage_acceptance.accepted ||
        request.reconciliation.coverage_acceptance.basis.empty() ||
        request.reconciliation.coverage_acceptance.version == 0) {
        needs_review(CertificateReason::MissingEvidence, "coverage.acceptance",
                     "coverage acceptance missing");
    }
    if (!synthetic_origin(request.reconciliation.coverage_acceptance.origin)) {
        needs_review(CertificateReason::ProductionTrustUnavailable, "coverage.origin",
                     "B3B only has synthetic coverage acceptance");
    }
    if (!request.reconciliation.external.synthetic_source) {
        needs_review(CertificateReason::ProductionTrustUnavailable, "external.source",
                     "external source is not synthetic; production verifier unavailable");
    } else {
        evaluation.synthetic_evidence = true;
    }
    if (!request.reconciliation.external.query_completed ||
        !request.reconciliation.external.all_coverages_query_completed) {
        needs_review(CertificateReason::QueryCoverageExpired, "external.query",
                     "all coverages are not QueryCompleted");
    }
    if (request.reconciliation.external.boundary_relation !=
        CoverageBoundaryRelation::CompatibleIdentityOnly) {
        fail(CertificateReason::Conflict, "external.boundary",
             "coverage boundary incompatible");
    }
    if (request.reconciliation.external.has_conflict ||
        !request.reconciliation.external.all_facts_valid) {
        fail(CertificateReason::Conflict, "external.facts",
             "external facts have conflicts/invalid entries");
    }
    for (const auto& order : request.reconciliation.external.orders) {
        if (validate_order_observation(order) != EvidenceError::None) {
            fail(CertificateReason::Conflict, "external.order", "invalid order observation");
        }
    }
    for (const auto& trade : request.reconciliation.external.trades) {
        if (validate_trade_observation(trade) != EvidenceError::None) {
            fail(CertificateReason::Conflict, "external.trade", "invalid trade observation");
        }
    }
    for (const auto& position : request.reconciliation.external.positions) {
        if (validate_position_observation(position) != EvidenceError::None) {
            fail(CertificateReason::Conflict, "external.position",
                 "invalid position observation");
        }
    }
    for (const auto& funds_fact : request.reconciliation.external.funds) {
        if (funds_fact.presence == ObservationPresence::Observed &&
            (!funds_fact.has_balance || !funds_fact.has_available ||
             !funds_fact.has_margin || !funds_fact.has_frozen)) {
            needs_review(CertificateReason::FundsIncomplete, "external.funds",
                         "required external funds field missing");
        } else if (validate_funds_observation(funds_fact) != EvidenceError::None) {
            fail(CertificateReason::Conflict, "external.funds", "invalid funds observation");
        }
    }
    for (const auto& issue : request.reconciliation_result.issues) {
        switch (issue.domain) {
        case ReconciliationDomain::Funds:
            needs_review(CertificateReason::FundsIncomplete, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::Positions:
            needs_review(CertificateReason::MultiContractIncomplete, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::UnknownSend:
            needs_review(CertificateReason::UnknownSend, issue.field.c_str(), issue.detail.c_str());
            break;
        case ReconciliationDomain::Audit:
            needs_review(CertificateReason::AuditIncomplete, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::KillLatch:
            needs_review(CertificateReason::KillActive, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::Coverage:
            needs_review(CertificateReason::QueryCoverageExpired, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::Identity:
            needs_review(CertificateReason::IdentityMismatch, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::Internal:
            needs_review(CertificateReason::R2Incomplete, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        case ReconciliationDomain::Orders:
        case ReconciliationDomain::Trades:
            needs_review(CertificateReason::MissingEvidence, issue.field.c_str(),
                         issue.detail.c_str());
            break;
        }
    }

    if (!request.coverage_consistency) {
        needs_review(CertificateReason::MissingEvidence, "coverage_consistency",
                     "coverage consistency evidence missing");
    } else {
        switch (request.coverage_consistency->status) {
        case CoverageConsistencyStatus::ConsistentForDeclaredScope:
            break;
        case CoverageConsistencyStatus::Conflict:
        case CoverageConsistencyStatus::SessionChanged:
            fail(CertificateReason::Conflict, "coverage_consistency",
                 "coverage consistency conflict/session change");
            break;
        default:
            needs_review(CertificateReason::QueryCoverageExpired, "coverage_consistency",
                         std::string(coverage_consistency_status_name(
                             request.coverage_consistency->status)));
            break;
        }
    }

    // UnknownSend / Audit / Kill / Funds / multi-contract.
    if (!request.reconciliation.unknown_sends.empty() ||
        !request.reconciliation.external.unknown_sends.empty()) {
        needs_review(CertificateReason::UnknownSend, "unknown_send",
                     "unknown send remains unresolved");
    }
    for (const auto& resolution : request.unknown_send_resolutions) {
        if (resolution.retry_permitted) {
            fail(CertificateReason::UnknownSend, "unknown_send.retry",
                 "unknown send claims retry permission");
        }
        if (resolution.status == UnknownSendResolutionStatus::Conflict) {
            fail(CertificateReason::UnknownSend, "unknown_send.resolution",
                 "unknown send resolution conflict");
        } else if (!resolution.resolved()) {
            needs_review(CertificateReason::UnknownSend, "unknown_send.resolution",
                         "unknown send unresolved");
        }
    }
    const auto audit_error = validate_audit_incomplete(request.reconciliation.audit);
    if (audit_error != EvidenceError::None) {
        if (audit_error == EvidenceError::MissingRequired ||
            audit_error == EvidenceError::NeedsReview) {
            needs_review(CertificateReason::AuditIncomplete, "audit", "audit fact incomplete");
        } else {
            fail(CertificateReason::AuditIncomplete, "audit", "audit fact invalid");
        }
    } else if (request.reconciliation.audit.active) {
        needs_review(CertificateReason::AuditIncomplete, "audit", "AuditIncomplete active");
    }
    const auto audit_loss = validate_audit_loss_relationship(request.reconciliation.audit);
    if (audit_loss == EvidenceError::NeedsReview) {
        needs_review(CertificateReason::LossGenerationMismatch, "audit.loss", "audit/loss incomplete");
    } else if (audit_loss != EvidenceError::None) {
        fail(CertificateReason::LossGenerationMismatch, "audit.loss", "audit/loss invalid");
    }
    if (request.reconciliation.audit.run != request.reconciliation.identity.run ||
        request.reconciliation.audit.journal != request.reconciliation.identity.journal ||
        !(request.reconciliation.audit.account == request.reconciliation.identity.account) ||
        request.reconciliation.audit.day != request.reconciliation.identity.day ||
        request.reconciliation.audit.recovery_epoch.value !=
            request.reconciliation.identity.recovery_epoch.value ||
        request.reconciliation.audit.loss_generation.value !=
            request.reconciliation.identity.loss_generation.value ||
        request.reconciliation.audit.latch_version.value !=
            request.reconciliation.identity.latch_version.value) {
        fail(CertificateReason::LossGenerationMismatch, "audit.identity", "audit identity mismatch");
    }
    if (request.reconciliation.kill_active) {
        needs_review(CertificateReason::KillActive, "kill", "Kill remains active");
    }
    if (request.reconciliation.latch_version.value !=
        request.reconciliation.identity.latch_version.value) {
        fail(CertificateReason::LatchVersionChanged, "latch", "latch version mismatch");
    }
    const auto& internal_funds = request.reconciliation.internal.funds;
    if (!internal_funds.balance || !internal_funds.available || !internal_funds.margin ||
        !internal_funds.frozen || internal_funds.currency.empty() ||
        internal_funds.currency_scale > 6 || internal_funds.funds_version == 0) {
        needs_review(CertificateReason::FundsIncomplete, "funds.internal",
                     "internal funds fields/version missing");
    }
    const auto internal_contracts = request.reconciliation.internal.contracts.empty()
        ? std::vector<InstrumentKey>{request.reconciliation.internal.contract}
        : request.reconciliation.internal.contracts;
    std::size_t observed_positions = 0;
    for (const auto& position : request.reconciliation.external.positions) {
        if (position.presence == ObservationPresence::Observed) ++observed_positions;
    }
    if (observed_positions < internal_contracts.size()) {
        needs_review(CertificateReason::MultiContractIncomplete, "position.coverage",
                     "not every internal contract has observed external position");
    }

    // Evidence fence / version comparison.
    if (valid_fence(request.candidate_fence) && valid_fence(request.current_fence)) {
        bool fence_changed = false;
        const auto changed = [&](CertificateReason reason, const char* field) {
            fence_changed = true;
            needs_review(reason, field, "current evidence fence changed");
        };
        if (request.candidate_fence.journal != request.current_fence.journal) {
            changed(CertificateReason::JournalChanged, "fence.journal");
        }
        if (request.candidate_fence.run != request.current_fence.run) {
            changed(CertificateReason::EvidenceVersionMismatch, "fence.run");
        }
        if (!(request.candidate_fence.account == request.current_fence.account)) {
            changed(CertificateReason::AccountChanged, "fence.account");
        }
        if (request.candidate_fence.day != request.current_fence.day) {
            changed(CertificateReason::TradingDayChanged, "fence.day");
        }
        if (!contract_sets_match(request.candidate_fence.contracts,
                                 request.current_fence.contracts)) {
            changed(CertificateReason::ContractUniverseChanged, "fence.contracts");
        }
        if (request.candidate_fence.recovery_epoch != request.current_fence.recovery_epoch) {
            changed(CertificateReason::RecoveryEpochChanged, "fence.recovery_epoch");
        }
        if (request.candidate_fence.loss_generation !=
            request.current_fence.loss_generation) {
            changed(CertificateReason::LossGenerationChanged, "fence.loss");
        }
        if (request.candidate_fence.latch_version != request.current_fence.latch_version) {
            changed(CertificateReason::LatchVersionChanged, "fence.latch");
        }
        if (request.candidate_fence.last_event_seq != request.current_fence.last_event_seq ||
            request.candidate_fence.last_core_sequence !=
                request.current_fence.last_core_sequence ||
            request.candidate_fence.last_ingress_sequence !=
                request.current_fence.last_ingress_sequence) {
            changed(CertificateReason::NewEconomicFact, "fence.sequence");
        }
        if (request.candidate_fence.coverage_version !=
                request.current_fence.coverage_version ||
            request.candidate_fence.observation_version !=
                request.current_fence.observation_version ||
            request.candidate_fence.profile_version !=
                request.current_fence.profile_version ||
            !(request.candidate_fence.source_session ==
              request.current_fence.source_session)) {
            changed(CertificateReason::QueryCoverageExpired, "fence.coverage");
        }
        if (request.candidate_fence.valid_until != 0 &&
            request.current_time > request.candidate_fence.valid_until) {
            changed(CertificateReason::Expired, "fence.valid_until");
        }
        evaluation.fence_matches = !fence_changed;
    } else {
        needs_review(CertificateReason::MissingEvidence, "fence", "evidence fence unavailable");
    }

    // Synthetic / production trust are always recorded, never issuance authority.
    if (evaluation.synthetic_evidence) {
        note(CertificateReason::SyntheticEvidence, "provenance",
             "synthetic external evidence");
    }
    note(CertificateReason::ProductionTrustUnavailable, "provenance",
         "production trusted evidence/issuer unavailable");

    if (failed) {
        evaluation.status = CertificateCandidateStatus::Failed;
        evaluation.candidate_structurally_valid = false;
        evaluation.evidence_level = CertificateEvidenceLevel::Structural;
    } else if (review) {
        evaluation.status = CertificateCandidateStatus::NeedsReview;
        evaluation.candidate_structurally_valid = false;
        evaluation.evidence_level = evaluation.synthetic_evidence
            ? CertificateEvidenceLevel::SyntheticExternal
            : CertificateEvidenceLevel::JournalVerified;
    } else {
        evaluation.status = CertificateCandidateStatus::NotIssuable;
        evaluation.candidate_structurally_valid = true;
        evaluation.evidence_level = evaluation.synthetic_evidence
            ? CertificateEvidenceLevel::SyntheticExternal
            : CertificateEvidenceLevel::ReconciledDeclaredScope;
    }
    if (request.provenance == CertificateEvidenceProvenance::TrustedExternal) {
        // Even a caller-claimed trusted provenance has no verifier in R3-B3B.
        evaluation.production_trust_available = false;
    }
    (void)structural_ok;
    return evaluation;
}

} // namespace

std::string_view certificate_evidence_level_name(
    CertificateEvidenceLevel level) noexcept {
    switch (level) {
    case CertificateEvidenceLevel::Structural: return "Structural";
    case CertificateEvidenceLevel::JournalVerified: return "JournalVerified";
    case CertificateEvidenceLevel::SyntheticExternal: return "SyntheticExternal";
    case CertificateEvidenceLevel::QueryCompletedCoverageUnknown:
        return "QueryCompletedCoverageUnknown";
    case CertificateEvidenceLevel::TrustedExternalCoverage: return "TrustedExternalCoverage";
    case CertificateEvidenceLevel::ReconciledDeclaredScope: return "ReconciledDeclaredScope";
    case CertificateEvidenceLevel::CandidateEligible: return "CandidateEligible";
    }
    return "InvalidLevel";
}

std::string_view certificate_evidence_provenance_name(
    CertificateEvidenceProvenance provenance) noexcept {
    switch (provenance) {
    case CertificateEvidenceProvenance::JournalSelfReported: return "JournalSelfReported";
    case CertificateEvidenceProvenance::HarnessExpected: return "HarnessExpected";
    case CertificateEvidenceProvenance::ExternalConfigUnverified: return "ExternalConfigUnverified";
    case CertificateEvidenceProvenance::SyntheticFake: return "SyntheticFake";
    case CertificateEvidenceProvenance::TrustedExternal: return "TrustedExternal";
    }
    return "InvalidProvenance";
}

std::string_view certificate_reason_name(CertificateReason reason) noexcept {
    switch (reason) {
    case CertificateReason::MissingEvidence: return "MissingEvidence";
    case CertificateReason::Conflict: return "Conflict";
    case CertificateReason::Expired: return "Expired";
    case CertificateReason::IdentityMismatch: return "IdentityMismatch";
    case CertificateReason::SyntheticEvidence: return "SyntheticEvidence";
    case CertificateReason::ProductionTrustUnavailable: return "ProductionTrustUnavailable";
    case CertificateReason::EvidenceVersionMismatch: return "EvidenceVersionMismatch";
    case CertificateReason::TradingDayChanged: return "TradingDayChanged";
    case CertificateReason::AccountChanged: return "AccountChanged";
    case CertificateReason::ContractUniverseChanged: return "ContractUniverseChanged";
    case CertificateReason::RecoveryEpochChanged: return "RecoveryEpochChanged";
    case CertificateReason::JournalChanged: return "JournalChanged";
    case CertificateReason::LossGenerationChanged: return "LossGenerationChanged";
    case CertificateReason::LossGenerationMismatch: return "LossGenerationMismatch";
    case CertificateReason::LatchVersionChanged: return "LatchVersionChanged";
    case CertificateReason::NewEconomicFact: return "NewEconomicFact";
    case CertificateReason::QueryCoverageExpired: return "QueryCoverageExpired";
    case CertificateReason::R2Incomplete: return "R2Incomplete";
    case CertificateReason::R2Failed: return "R2Failed";
    case CertificateReason::ReconciliationNotReconciled: return "ReconciliationNotReconciled";
    case CertificateReason::UnknownSend: return "UnknownSend";
    case CertificateReason::AuditIncomplete: return "AuditIncomplete";
    case CertificateReason::KillActive: return "KillActive";
    case CertificateReason::FundsIncomplete: return "FundsIncomplete";
    case CertificateReason::MultiContractIncomplete: return "MultiContractIncomplete";
    case CertificateReason::ResourceFailure: return "ResourceFailure";
    case CertificateReason::InternalFailure: return "InternalFailure";
    }
    return "InvalidReason";
}

CertificateEvidenceFence make_evidence_fence(const ReconciliationRequest& request) {
    CertificateEvidenceFence fence;
    fence.journal = request.identity.journal;
    fence.run = request.identity.run;
    fence.account = request.identity.account;
    fence.day = request.identity.day;
    fence.contracts = request.internal.contracts.empty()
        ? std::vector<InstrumentKey>{request.internal.contract}
        : request.internal.contracts;
    fence.recovery_epoch = request.identity.recovery_epoch;
    fence.loss_generation = request.identity.loss_generation;
    fence.latch_version = request.identity.latch_version;
    fence.last_event_seq = request.internal.last_event_seq;
    fence.last_core_sequence = request.internal.last_core_sequence;
    fence.last_ingress_sequence = request.internal.last_ingress_sequence;
    fence.profile_version = request.identity.config.profile_version;
    fence.source_session = request.identity.external_session;
    std::uint64_t version{};
    for (const auto& coverage : request.external.coverages) {
        version = std::max(version, coverage.observation_version);
    }
    fence.coverage_version = version;
    fence.observation_version = version;
    fence.valid_until = 0;
    return fence;
}

CertificateCandidateEvaluation evaluate_certificate_candidate_evidence(
    const CertificateCandidateEvaluationRequest& request) {
    try {
        return evaluate_impl(request);
    } catch (...) {
        CertificateCandidateEvaluation failure;
        failure.status = CertificateCandidateStatus::Failed;
        failure.candidate_structurally_valid = false;
        failure.synthetic_evidence = true;
        failure.production_trust_available = false;
        failure.fence_matches = false;
        failure.evidence_level = CertificateEvidenceLevel::Structural;
        return failure;
    }
}

bool certificate_evaluation_has_reason(
    const CertificateCandidateEvaluation& evaluation, CertificateReason reason) noexcept {
    return std::any_of(evaluation.reasons.begin(), evaluation.reasons.end(),
                       [reason](const CertificateReasonFact& fact) {
                           return fact.reason == reason;
                       });
}

} // namespace r3
} // namespace p03




