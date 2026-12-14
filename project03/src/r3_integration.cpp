#include "p03/r3_integration.hpp"
#include <exception>
#include <utility>

namespace p03 {
namespace r3 {
using namespace r3b0;
namespace {

bool fence_ready(const CertificateEvidenceFence& fence) noexcept {
    return fence.journal.valid() && fence.run.valid() && fence.day.valid() &&
        !fence.account.account.empty() && !fence.contracts.empty() &&
        fence.recovery_epoch.value != 0 && fence.source_session.valid() &&
        !fence.profile_version.empty();
}

R3IntegrationResult run_impl(const R3IntegrationRequest& request) {
    R3IntegrationResult result;
    result.schema_version = request.schema_version;
    result.identity_checked = request.expected_identity.has_value();
    result.source_contract = validate_external_source_contract(request.source_capabilities);
    result.production_trust_available = false;

    ExternalFactRequest read_request = request.external_request;
    read_request.identity = request.observed_identity;
    read_request.expected_account = request.observed_identity.account.account;
    read_request.expected_day = request.internal.day;
    read_request.contracts = request.internal.contracts.empty()
        ? std::vector<InstrumentKey>{request.internal.contract}
        : request.internal.contracts;
    if (read_request.kinds.empty()) {
        read_request.kinds = {QueryEvidenceKind::Orders, QueryEvidenceKind::Trades,
                              QueryEvidenceKind::Positions, QueryEvidenceKind::Funds};
    }
    ExternalFactReader reader(request.external_query);
    result.external = reader.read(read_request);
    result.coverage = assess_coverage_consistency(
        query_frames_from_read(result.external), request.source_capabilities);

    if (request.expected_identity) {
        if (request.expected_identity->production_trust_available ||
            request.expected_identity->source_id.empty() ||
            request.expected_identity->source_version.empty()) {
            result.identity_error = EvidenceError::UntrustedSource;
        } else {
            result.identity_error = validate_observed_identity_against_source(
                request.observed_identity, *request.expected_identity);
        }
    }

    ReconciliationRequest effective;
    effective.internal = request.internal;
    effective.identity = request.observed_identity;
    effective.external = result.external;
    effective.coverage_acceptance = request.coverage_acceptance;
    effective.unknown_sends = request.unknown_sends;
    effective.audit = request.audit;
    effective.kill_active = request.kill_active;
    effective.latch_version = request.latch_version;
    effective.coverage_acceptance.accepted = request.coverage_acceptance.accepted &&
        result.coverage.status == CoverageConsistencyStatus::ConsistentForDeclaredScope;

    effective.unknown_sends.clear();
    effective.external.unknown_sends.clear();
    const auto resolve_one = [&](const UnknownSendFact& fact) {
        const auto resolution = resolve_unknown_send(fact, result.external, result.coverage);
        result.unknown_resolutions.push_back(resolution);
        if (!resolution.resolved()) effective.unknown_sends.push_back(fact);
    };
    for (const auto& unknown : request.unknown_sends) resolve_one(unknown);
    for (const auto& unknown : result.external.unknown_sends) resolve_one(unknown);

    result.reconciliation = reconcile(effective);
    ReconciliationResult candidate_reconciliation = result.reconciliation;
    if (result.identity_error != EvidenceError::None) {
        candidate_reconciliation.status = ReconciliationStatus::Failed;
        ++candidate_reconciliation.blocking_issue_count;
        candidate_reconciliation.issues.push_back(ReconciliationIssue{
            result.identity_error, ReconciliationDomain::Identity, "expected_identity",
            "expected identity source mismatch or unavailable", true});
    }

    CertificateEvidenceFence candidate_fence = request.candidate_fence;
    if (!fence_ready(candidate_fence)) candidate_fence = make_evidence_fence(effective);
    CertificateEvidenceFence current_fence = request.current_fence;
    if (!fence_ready(current_fence)) current_fence = candidate_fence;

    CertificateCandidateEvaluationRequest candidate_request;
    candidate_request.schema_version = request.schema_version;
    candidate_request.candidate_id = request.candidate_id;
    candidate_request.candidate_version = request.candidate_version;
    candidate_request.reconciliation = effective;
    candidate_request.reconciliation_result = candidate_reconciliation;
    candidate_request.candidate_fence = candidate_fence;
    candidate_request.current_fence = current_fence;
    candidate_request.provenance = request.provenance;
    candidate_request.synthetic_evidence = request.synthetic_evidence;
    candidate_request.current_time = request.current_time;
    candidate_request.coverage_consistency = result.coverage;
    candidate_request.unknown_send_resolutions = result.unknown_resolutions;
    result.candidate = evaluate_certificate_candidate_evidence(candidate_request);
    result.reconciliation = candidate_reconciliation;
    result.synthetic_evidence = result.candidate.synthetic_evidence;
    result.production_trust_available = false;
    return result;
}

} // namespace

R3IntegrationResult run_r3_integration(const R3IntegrationRequest& request) {
    try {
        return run_impl(request);
    } catch (...) {
        R3IntegrationResult failed;
        failed.candidate.status = CertificateCandidateStatus::Failed;
        failed.candidate.candidate_structurally_valid = false;
        failed.candidate.synthetic_evidence = true;
        failed.candidate.production_trust_available = false;
        failed.production_trust_available = false;
        failed.synthetic_evidence = true;
        return failed;
    }
}

} // namespace r3
} // namespace p03

