#pragma once
// R3-B3C/D integration orchestration. Connects an R2 internal snapshot, an
// independent expected-identity source (if supplied), the B1 read adapter, B3C
// coverage/UnknownSend resolution, B2 reconciliation and B3B candidate
// evaluation. It never issues a certificate and never sends/cancels orders.
#include "p03/r3_certificate_candidate.hpp"
#include "p03/r3_external_evidence.hpp"
#include "p03/r3_external_fact_reader.hpp"
#include "p03/r3_reconciliation_engine.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p03 {
namespace r3 {

struct R3IntegrationRequest {
    std::uint32_t schema_version{r3b0::evidence_schema_version};
    std::string candidate_id{"candidate"};
    std::string candidate_version{"1"};
    ReconciliationInternalSnapshot internal;
    r3b0::RecoveryIdentityFact observed_identity;
    ExternalFactQuery external_query;
    ExternalFactRequest external_request;
    std::optional<ExpectedIdentityRecord> expected_identity;
    ExternalCoverageAcceptance coverage_acceptance;
    std::vector<r3b0::UnknownSendFact> unknown_sends;
    r3b0::AuditIncompleteFact audit;
    bool kill_active{};
    GateLatchVersion latch_version;
    ExternalSourceCapabilities source_capabilities;
    CertificateEvidenceFence candidate_fence;
    CertificateEvidenceFence current_fence;
    CertificateEvidenceProvenance provenance{CertificateEvidenceProvenance::SyntheticFake};
    bool synthetic_evidence{true};
    LogicalTime current_time{};
};

struct R3IntegrationResult {
    std::uint32_t schema_version{r3b0::evidence_schema_version};
    bool identity_checked{};
    r3b0::EvidenceError identity_error{r3b0::EvidenceError::None};
    ExternalSourceContractAssessment source_contract;
    ExternalFactReadResult external;
    CoverageConsistencyResult coverage;
    std::vector<UnknownSendResolutionResult> unknown_resolutions;
    ReconciliationResult reconciliation;
    CertificateCandidateEvaluation candidate;
    bool production_trust_available{false};
    bool synthetic_evidence{true};
};

[[nodiscard]] R3IntegrationResult run_r3_integration(
    const R3IntegrationRequest&);

} // namespace r3
} // namespace p03
