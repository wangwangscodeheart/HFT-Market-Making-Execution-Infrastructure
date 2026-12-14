#pragma once
// R3-B3B CertificateCandidate pure evaluator. It never issues a valid
// RecoveryCertificate, never produces ReadyPaused/DispatchEligible, and never
// grants send/cancel authority. It evaluates already-collected evidence plus an
// evidence fence against a caller-supplied current fence.
#include "p03/r3_external_evidence.hpp"
#include "p03/r3_reconciliation_engine.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace p03 {
namespace r3 {
using r3b0::ExternalAccountIdentity;

enum class CertificateEvidenceLevel {
    Structural,
    JournalVerified,
    SyntheticExternal,
    QueryCompletedCoverageUnknown,
    TrustedExternalCoverage,
    ReconciledDeclaredScope,
    CandidateEligible
};
[[nodiscard]] std::string_view certificate_evidence_level_name(
    CertificateEvidenceLevel) noexcept;

enum class CertificateEvidenceProvenance {
    JournalSelfReported,
    HarnessExpected,
    ExternalConfigUnverified,
    SyntheticFake,
    TrustedExternal
};
[[nodiscard]] std::string_view certificate_evidence_provenance_name(
    CertificateEvidenceProvenance) noexcept;

enum class CertificateReason {
    MissingEvidence,
    Conflict,
    Expired,
    IdentityMismatch,
    SyntheticEvidence,
    ProductionTrustUnavailable,
    EvidenceVersionMismatch,
    TradingDayChanged,
    AccountChanged,
    ContractUniverseChanged,
    RecoveryEpochChanged,
    JournalChanged,
    LossGenerationChanged,
    LossGenerationMismatch,
    LatchVersionChanged,
    NewEconomicFact,
    QueryCoverageExpired,
    R2Incomplete,
    R2Failed,
    ReconciliationNotReconciled,
    UnknownSend,
    AuditIncomplete,
    KillActive,
    FundsIncomplete,
    MultiContractIncomplete,
    ResourceFailure,
    InternalFailure
};
[[nodiscard]] std::string_view certificate_reason_name(CertificateReason) noexcept;

struct CertificateReasonFact {
    CertificateReason reason{CertificateReason::MissingEvidence};
    std::string field;
    std::string detail;
};

struct CertificateEvidenceFence {
    JournalIdentity journal;
    RunId run;
    ExternalAccountIdentity account;
    TradingDay day;
    std::vector<InstrumentKey> contracts;
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    GateLatchVersion latch_version;
    std::uint64_t last_event_seq{};
    std::uint64_t last_core_sequence{};
    std::uint64_t last_ingress_sequence{};
    std::uint64_t coverage_version{};
    std::uint64_t observation_version{};
    std::string profile_version;
    SourceSessionIdentity source_session;
    LogicalTime valid_until{};
};

struct CertificateCandidateEvaluationRequest {
    std::uint32_t schema_version{r3b0::evidence_schema_version};
    std::string candidate_id;
    std::string candidate_version;
    ReconciliationRequest reconciliation;
    ReconciliationResult reconciliation_result;
    CertificateEvidenceFence candidate_fence;
    CertificateEvidenceFence current_fence;
    CertificateEvidenceProvenance provenance{CertificateEvidenceProvenance::SyntheticFake};
    bool synthetic_evidence{true};
    LogicalTime current_time{};
    std::optional<CoverageConsistencyResult> coverage_consistency;
    std::vector<UnknownSendResolutionResult> unknown_send_resolutions;
};

struct CertificateCandidateEvaluation {
    std::uint32_t schema_version{r3b0::evidence_schema_version};
    std::string candidate_id;
    std::string candidate_version;
    r3b0::CertificateCandidateStatus status{r3b0::CertificateCandidateStatus::NotIssuable};
    CertificateEvidenceLevel evidence_level{CertificateEvidenceLevel::Structural};
    bool candidate_structurally_valid{};
    bool synthetic_evidence{true};
    bool production_trust_available{false};
    bool fence_matches{};
    CertificateEvidenceFence candidate_fence;
    CertificateEvidenceFence current_fence;
    std::vector<CertificateReasonFact> reasons;
};

[[nodiscard]] CertificateEvidenceFence make_evidence_fence(
    const ReconciliationRequest&);
[[nodiscard]] CertificateCandidateEvaluation evaluate_certificate_candidate_evidence(
    const CertificateCandidateEvaluationRequest&);
[[nodiscard]] bool certificate_evaluation_has_reason(
    const CertificateCandidateEvaluation&, CertificateReason) noexcept;
// Reuses B0 semantics: no candidate evaluation can be issued in R3-B3B.
[[nodiscard]] constexpr bool certificate_evaluation_issuable(
    const CertificateCandidateEvaluation&) noexcept { return false; }

} // namespace r3
} // namespace p03



