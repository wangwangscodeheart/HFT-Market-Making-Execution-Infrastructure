#pragma once
// R3-B3C external evidence contracts: unverified expected-identity source,
// vendor-neutral read-only source capabilities, non-atomic query coverage
// consistency, UnknownSend resolution, and generation/audit source contracts.
// Nothing here establishes production trust or enables sending.
#include "p03/r3_external_fact_reader.hpp"
#include "p03/r3b0_recovery_evidence.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p03 {
namespace r3 {

enum class IdentitySourceKind {
    JournalSelfReported,
    HarnessExpected,
    SyntheticFake,
    ExternalConfigFile,
    TrustedAttested
};
[[nodiscard]] std::string_view identity_source_kind_name(IdentitySourceKind) noexcept;

enum class IdentitySourceIssue {
    None,
    FileMissing,
    FileTooLarge,
    MissingField,
    InvalidField,
    UnsupportedVersion,
    ProductionTrustClaimRejected,
    SourceIsolationViolation,
    IdentityMismatch,
    GenerationMismatch,
    ProductionTrustUnavailable
};
[[nodiscard]] std::string_view identity_source_issue_name(IdentitySourceIssue) noexcept;

struct ExpectedIdentityRecord {
    r3b0::RecoveryIdentityFact identity;
    std::vector<InstrumentKey> contracts;
    std::string source_id;
    std::string source_version;
    bool production_trust_available{false};
};

struct IdentitySourceAssessment {
    bool loaded{};
    bool source_isolated{};
    bool production_trust_available{false};
    IdentitySourceKind source_kind{IdentitySourceKind::ExternalConfigFile};
    r3b0::RecoveryIdentityFact expected;
    std::vector<InstrumentKey> contracts;
    std::string source_id;
    std::string source_version;
    std::vector<IdentitySourceIssue> issues;
};

[[nodiscard]] bool identity_source_isolation_ok(
    const std::filesystem::path& source_path,
    const std::filesystem::path& journal_path);
[[nodiscard]] IdentitySourceAssessment load_expected_identity_file(
    const std::filesystem::path& source_path,
    const std::filesystem::path& journal_path);
[[nodiscard]] r3b0::EvidenceError validate_observed_identity_against_source(
    const r3b0::RecoveryIdentityFact& observed,
    const ExpectedIdentityRecord& expected) noexcept;

// ---------------------------------------------------------------------------
// Read-only external source contract (vendor-neutral; no real CTP SDK here)
// ---------------------------------------------------------------------------
enum class ExternalSourceKind { VendorNeutralReadOnly, CtpReadOnly, FakeSynthetic };
[[nodiscard]] std::string_view external_source_kind_name(ExternalSourceKind) noexcept;

struct ExternalSourceCapabilities {
    ExternalSourceKind kind{ExternalSourceKind::VendorNeutralReadOnly};
    std::string vendor;
    std::string profile;
    std::string sdk_version;
    bool sdk_available{};
    bool capabilities_known{};
    bool supports_order_query{};
    bool supports_trade_query{};
    bool supports_position_query{};
    bool supports_funds_query{};
    bool supports_atomic_snapshot{};
    bool supports_lossless_tail{};
    bool supports_verified_watermark{};
    bool supports_external_quiescence{};
    bool production_trusted{};
};

[[nodiscard]] bool ctp_sdk_available() noexcept;
[[nodiscard]] ExternalSourceCapabilities ctp_read_only_capabilities() noexcept;
[[nodiscard]] ExternalSourceCapabilities fake_read_only_capabilities() noexcept;

enum class ExternalSourceContractStatus {
    ValidForSyntheticTest,
    SdkUnavailable,
    ProductionTrustUnavailable,
    Invalid
};
[[nodiscard]] std::string_view external_source_contract_status_name(
    ExternalSourceContractStatus) noexcept;

struct ExternalSourceContractAssessment {
    ExternalSourceContractStatus status{ExternalSourceContractStatus::Invalid};
    bool production_trust_available{false};
    bool synthetic{false};
    std::string detail;
};
[[nodiscard]] ExternalSourceContractAssessment validate_external_source_contract(
    const ExternalSourceCapabilities&);

// ---------------------------------------------------------------------------
// Coverage consistency / fence
// ---------------------------------------------------------------------------
struct ExternalQueryFrame {
    QueryId query;
    QueryEvidenceKind kind{QueryEvidenceKind::Orders};
    std::string source;
    std::string session;
    std::uint64_t session_epoch{};
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    std::string account;
    TradingDay day;
    std::vector<InstrumentKey> contracts;
    std::string profile;
    std::uint64_t request_sequence{};
    std::uint64_t response_sequence{};
    std::uint64_t observation_version{};
    QueryEndStatus end{QueryEndStatus::Failed};
    CoverageBoundaryMethod boundary{CoverageBoundaryMethod::Unknown};
    std::uint64_t live_report_sequence{};
    bool session_changed{};
    bool disconnected{};
};

struct CoverageFence {
    std::string source;
    std::string session;
    std::string profile;
    std::string account;
    TradingDay day;
    std::vector<InstrumentKey> contracts;
    std::uint64_t session_epoch{};
    std::uint64_t request_sequence{};
    std::uint64_t response_sequence{};
    std::uint64_t observation_version{};
    std::uint64_t live_report_sequence{};
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    CoverageBoundaryMethod boundary{CoverageBoundaryMethod::Unknown};
    bool synthetic{};
};

enum class CoverageConsistencyStatus {
    ConsistentForDeclaredScope,
    NotQueried,
    QueryFailed,
    Partial,
    CoverageUnknown,
    Conflict,
    SessionChanged,
    NeedsReview
};
[[nodiscard]] std::string_view coverage_consistency_status_name(
    CoverageConsistencyStatus) noexcept;

struct CoverageConsistencyResult {
    CoverageConsistencyStatus status{CoverageConsistencyStatus::NotQueried};
    CoverageFence fence;
    std::vector<std::string> issues;
    bool production_trust_available{false};
    bool synthetic{};
};

[[nodiscard]] std::vector<ExternalQueryFrame> query_frames_from_read(
    const ExternalFactReadResult&);
[[nodiscard]] CoverageConsistencyResult assess_coverage_consistency(
    const std::vector<ExternalQueryFrame>&, const ExternalSourceCapabilities&);

// ---------------------------------------------------------------------------
// UnknownSend trusted resolution contract
// ---------------------------------------------------------------------------
enum class UnknownSendResolutionStatus {
    Unresolved,
    ResolvedAccepted,
    ResolvedRejected,
    ProvenNotSent,
    Conflict
};
[[nodiscard]] std::string_view unknown_send_resolution_status_name(
    UnknownSendResolutionStatus) noexcept;

struct UnknownSendResolutionResult {
    r3b0::UnknownSendFact fact;
    UnknownSendResolutionStatus status{UnknownSendResolutionStatus::Unresolved};
    std::string detail;
    std::vector<std::string> evidence_refs;
    bool retry_permitted{false};
    [[nodiscard]] bool resolved() const noexcept {
        return status == UnknownSendResolutionStatus::ResolvedAccepted ||
            status == UnknownSendResolutionStatus::ResolvedRejected ||
            status == UnknownSendResolutionStatus::ProvenNotSent;
    }
};

[[nodiscard]] UnknownSendResolutionResult resolve_unknown_send(
    const r3b0::UnknownSendFact&, const ExternalFactReadResult&,
    const CoverageConsistencyResult&);

// ---------------------------------------------------------------------------
// Generation / audit source contracts
// ---------------------------------------------------------------------------
enum class GenerationSourceStatus { Missing, Uninitialized, ValidUnverified, ProductionTrusted };
[[nodiscard]] std::string_view generation_source_status_name(
    GenerationSourceStatus) noexcept;

struct GenerationSourceRecord {
    JournalIdentity journal;
    RunId run;
    RecoveryEpoch recovery_epoch;
    LossGeneration loss_generation;
    GateLatchVersion latch_version;
    std::string source_id;
    std::string source_version;
    bool production_trust_available{false};
};

struct GenerationSourceAssessment {
    GenerationSourceStatus status{GenerationSourceStatus::Missing};
    bool production_trust_available{false};
    std::vector<IdentitySourceIssue> issues;
};

[[nodiscard]] GenerationSourceAssessment validate_generation_source(
    const GenerationSourceRecord&);
[[nodiscard]] bool marker_generation_matches(
    const GenerationSourceRecord&, const ReplayMarkerInfo&) noexcept;

struct AuditSourceRecord {
    r3b0::AuditIncompleteFact audit;
    std::string source_id;
    std::string source_version;
    bool production_trust_available{false};
};

struct AuditSourceAssessment {
    bool valid{};
    bool production_trust_available{false};
    std::vector<IdentitySourceIssue> issues;
};

[[nodiscard]] AuditSourceAssessment validate_audit_source(const AuditSourceRecord&);

} // namespace r3
} // namespace p03

