#pragma once
// M1D-R3B0 recovery evidence foundation. These are value contracts and pure
// validators only. They do not query external venues, mutate OMS/CoreLoop, issue
// RecoveryCertificates, grant dispatch eligibility, or send/cancel orders.
#include "p03/core_replay.hpp"
#include "p03/journal_facts.hpp"
#include "p03/ledger.hpp"
#include "p03/oms.hpp"
#include "p03/recovery_facts.hpp"
#include "p03/types.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p03 {
namespace r3b0 {

inline constexpr std::size_t max_text_bytes = 128;
inline constexpr std::size_t max_container_items = 256;
inline constexpr std::uint32_t evidence_schema_version = 1;

enum class EvidenceError {
    None,
    InvalidInput,
    MissingRequired,
    WrongIdentity,
    WrongTradingDay,
    CrossDayMix,
    UnsupportedVersion,
    EpochRegression,
    UntrustedSource,
    OutOfRange,
    Overflow,
    TooLarge,
    Duplicate,
    Conflict,
    Incomplete,
    QueryFailed,
    CoverageUnknown,
    NeedsReview,
    NotQueried,
    OutOfOrder,
    NotAuthorized,
    InternalFailure
};
[[nodiscard]] std::string_view evidence_error_name(EvidenceError) noexcept;

// ---------------------------------------------------------------------------
// Trusted identity foundation
// ---------------------------------------------------------------------------
enum class IdentityProvenance {
    JournalSelfReported,      // A: read from the file
    HarnessExpected,          // B: explicit test expectation
    ExternalConfigUnverified, // unverified external config file; not production trust
    TrustedProduction         // C: intentionally rejected in R3-B0
};
[[nodiscard]] std::string_view identity_provenance_name(IdentityProvenance) noexcept;

struct ExternalAccountIdentity {
    std::string account;
    std::string environment;
    std::string broker;
    bool operator==(const ExternalAccountIdentity&) const = default;
};

struct CoreConfigIdentity {
    std::string config_id;
    std::uint32_t config_crc32{};
    std::string profile_version;
    bool operator==(const CoreConfigIdentity&) const = default;
};

// A recovery identity is deliberately explicit about provenance. R3-B0 accepts
// only JournalSelfReported/HarnessExpected; TrustedProduction is rejected and
// production_identity_trust_available() remains false.
struct RecoveryIdentityFact {
    std::uint32_t schema_version{evidence_schema_version};
    IdentityProvenance provenance{IdentityProvenance::JournalSelfReported};
    JournalIdentity journal;
    RunId run;
    std::uint64_t instance{};
    TradingDay day;
    InstrumentKey contract;
    CoreConfigIdentity config;
    RecoveryEpoch recovery_epoch{};
    LossGeneration loss_generation{};
    GateLatchVersion latch_version{};
    ExternalAccountIdentity account;
    SourceSessionIdentity external_session;
};

[[nodiscard]] EvidenceError validate_recovery_identity(const RecoveryIdentityFact&) noexcept;
[[nodiscard]] EvidenceError validate_identity_against_expected(
    const RecoveryIdentityFact& observed, const RecoveryIdentityFact& expected) noexcept;
[[nodiscard]] EvidenceError validate_identity_progress(
    const RecoveryIdentityFact& previous, const RecoveryIdentityFact& next) noexcept;
// R3-B0 has no trusted production identity provider. This is intentionally false
// even for a structurally valid Harness or Journal self-reported identity.
[[nodiscard]] constexpr bool production_identity_trust_available() noexcept { return false; }

// ---------------------------------------------------------------------------
// External query coverage
// ---------------------------------------------------------------------------
struct QueryCoverageObservation {
    std::uint32_t schema_version{evidence_schema_version};
    QueryCoverageFact fact;
    ObservationMetadata metadata;
    EvidenceOrigin origin{EvidenceOrigin::Unverified};
    std::uint64_t observation_version{};
    Error query_error{Error::None};
    // Never set true by R3-B0; absence is not inferred from an empty response.
    bool absence_semantics_proven{false};
};

enum class QueryCoverageAssessment {
    InvalidShape,
    QueryFailed,
    Incomplete,
    CoverageUnknown,
    QueryCompleted,
    NeedsReview
};
[[nodiscard]] std::string_view query_coverage_assessment_name(QueryCoverageAssessment) noexcept;
[[nodiscard]] EvidenceError validate_query_coverage(const QueryCoverageObservation&) noexcept;
[[nodiscard]] QueryCoverageAssessment assess_query_coverage(
    const QueryCoverageObservation&) noexcept;
// QueryCompleted still does not prove coverage sufficiency or an atomic snapshot.
[[nodiscard]] constexpr bool query_coverage_is_sufficient(
    QueryCoverageAssessment) noexcept { return false; }

enum class CoverageBoundaryRelation {
    CompatibleIdentityOnly,
    WrongIdentity,
    WrongTradingDay,
    WrongScope,
    BoundaryMethodMismatch,
    Invalid
};
[[nodiscard]] std::string_view coverage_boundary_relation_name(
    CoverageBoundaryRelation) noexcept;
[[nodiscard]] CoverageBoundaryRelation compare_coverage_boundaries(
    const QueryCoverageObservation& left, const QueryCoverageObservation& right) noexcept;
[[nodiscard]] EvidenceError validate_observation_scope_against_coverage(
    std::string_view account, TradingDay day, const InstrumentKey& contract,
    const QueryCoverageObservation& coverage) noexcept;
[[nodiscard]] EvidenceError validate_observation_sequence(
    const std::vector<std::uint64_t>& sequences) noexcept;

// ---------------------------------------------------------------------------
// OMS external observation
// ---------------------------------------------------------------------------
enum class ExternalOrderStatus {
    Unknown,
    Working,
    PartiallyFilled,
    Filled,
    Canceled,
    Rejected
};
[[nodiscard]] std::string_view external_order_status_name(ExternalOrderStatus) noexcept;

struct OrderObservationFact {
    std::uint32_t schema_version{evidence_schema_version};
    std::optional<OrderId> local_order;
    std::optional<ClientOrderId> client_order;
    std::optional<ExternalOrderIdentity> external_order;
    std::string account;
    std::string instrument;
    TradingDay day;
    ExternalOrderStatus status{ExternalOrderStatus::Unknown};
    Lots cumulative_filled{};
    Lots remaining{};
    std::optional<Lots> original_quantity;
    CancelState cancel_state{CancelState::None};
    SourceSessionIdentity source_session;
    EvidenceOrigin origin{EvidenceOrigin::Unverified};
    std::uint64_t observation_sequence{};
    LogicalTime observed_at{};
    std::optional<QueryCoverageIdentity> coverage;
    std::uint64_t observation_version{};
    ObservationMetadata metadata;
};

enum class OrderIdentityKind {
    Complete,
    RequestOnly,
    Unidentified,
    LocalOnly,
    Invalid
};
[[nodiscard]] std::string_view order_identity_kind_name(OrderIdentityKind) noexcept;
[[nodiscard]] EvidenceError validate_order_observation(
    const OrderObservationFact&) noexcept;
[[nodiscard]] OrderIdentityKind classify_order_observation(
    const OrderObservationFact&) noexcept;

enum class ExternalAliasMatch { Match, Mismatch, InsufficientIdentity, Invalid };
[[nodiscard]] ExternalAliasMatch compare_external_aliases(
    const ExternalOrderIdentity& left, const SourceSessionIdentity& left_session,
    const ExternalOrderIdentity& right, const SourceSessionIdentity& right_session) noexcept;

// ---------------------------------------------------------------------------
// Trade observation
// ---------------------------------------------------------------------------
struct TradeObservationFact {
    std::uint32_t schema_version{evidence_schema_version};
    TradeKey key;
    std::optional<OrderId> local_order;
    std::optional<ExternalOrderIdentity> external_order;
    std::string instrument;
    Side side{Side::Buy};
    Offset offset{Offset::Open};
    Lots quantity{};
    Ticks price{};
    SourceSessionIdentity source_session;
    EvidenceOrigin origin{EvidenceOrigin::Unverified};
    std::uint64_t observation_sequence{};
    LogicalTime observed_at{};
    std::optional<QueryCoverageIdentity> coverage;
    std::uint64_t observation_version{};
    ObservationMetadata metadata;
};

enum class TradeObservationRelation { Distinct, Identical, Conflicting, Invalid };
[[nodiscard]] std::string_view trade_observation_relation_name(
    TradeObservationRelation) noexcept;
[[nodiscard]] EvidenceError validate_trade_observation(
    const TradeObservationFact&) noexcept;
[[nodiscard]] TradeObservationRelation compare_trade_observations(
    const TradeObservationFact& left, const TradeObservationFact& right) noexcept;

// ---------------------------------------------------------------------------
// Position and funds observation
// ---------------------------------------------------------------------------
enum class ObservationPresence { NotQueried, QueryFailed, Observed };
[[nodiscard]] std::string_view observation_presence_name(ObservationPresence) noexcept;

struct PositionObservationFact {
    std::uint32_t schema_version{evidence_schema_version};
    ObservationPresence presence{ObservationPresence::NotQueried};
    Error query_error{Error::None};
    ExternalAccountIdentity account;
    TradingDay day;
    InstrumentKey contract;
    std::array<Lots, 4> booked{};
    std::array<Lots, 4> frozen{};
    std::array<Lots, 4> in_transit{};
    SourceSessionIdentity source_session;
    EvidenceOrigin origin{EvidenceOrigin::Unverified};
    std::uint64_t observation_sequence{};
    LogicalTime observed_at{};
    std::optional<QueryCoverageIdentity> coverage;
    std::uint64_t observation_version{};
    ObservationMetadata metadata;
    bool operator==(const PositionObservationFact&) const = default;
};

[[nodiscard]] EvidenceError validate_position_observation(
    const PositionObservationFact&) noexcept;

struct FundsObservationFact {
    std::uint32_t schema_version{evidence_schema_version};
    ObservationPresence presence{ObservationPresence::NotQueried};
    Error query_error{Error::None};
    ExternalAccountIdentity account;
    TradingDay day;
    std::uint64_t position_epoch{};
    std::string currency;
    std::uint32_t currency_scale{2};
    bool has_balance{true};
    bool has_available{true};
    bool has_margin{true};
    bool has_frozen{true};
    Money balance{}, available{}, margin{}, frozen{};
    SourceSessionIdentity source_session;
    EvidenceOrigin origin{EvidenceOrigin::Unverified};
    std::uint64_t observation_sequence{};
    LogicalTime observed_at{};
    std::optional<QueryCoverageIdentity> coverage;
    std::uint64_t observation_version{};
    ObservationMetadata metadata;
    bool operator==(const FundsObservationFact&) const = default;
};

[[nodiscard]] EvidenceError validate_funds_observation(
    const FundsObservationFact&) noexcept;
[[nodiscard]] EvidenceError validate_position_funds_scope(
    const PositionObservationFact&, const FundsObservationFact&,
    std::string_view expected_account, TradingDay expected_day) noexcept;

// ---------------------------------------------------------------------------
// Unknown send
// ---------------------------------------------------------------------------
enum class UnknownSendKind { NewOrder, Cancel };
enum class UnknownSendReason {
    NoExternalConfirmation,
    QueryIncomplete,
    QueryUnavailable,
    ConflictingEvidence,
    SessionLost,
    ManualReview
};
enum class UnknownSendState { Open, ResolvedAbsent, ResolvedPresent, Failed };

struct UnknownSendFact {
    std::uint32_t schema_version{evidence_schema_version};
    UnknownSendKind kind{UnknownSendKind::NewOrder};
    OrderId order;
    CommandId command;
    std::optional<CancelActionId> cancel;
    ReservationId reservation;
    RunId run;
    JournalIdentity journal;
    JournalSequence acknowledged_prefix{};
    bool journal_prefix_confirmed{};
    bool may_have_been_sent{true};
    std::optional<bool> external_exists;
    std::optional<ExternalOrderIdentity> external_order;
    std::optional<QueryCoverageIdentity> coverage;
    UnknownSendReason reason{UnknownSendReason::NoExternalConfirmation};
    UnknownSendState state{UnknownSendState::Open};
    bool manual_review_required{true};
    LogicalTime first_unknown_at{};
    std::uint64_t observation_version{};
    Error query_error{Error::None};
};

[[nodiscard]] EvidenceError validate_unknown_send(const UnknownSendFact&) noexcept;
// Structural guarantee for R3-B0: no UnknownSend can become a retry command.
[[nodiscard]] constexpr bool unknown_send_retry_permitted(
    const UnknownSendFact&) noexcept { return false; }

// ---------------------------------------------------------------------------
// AuditIncomplete / LossGeneration
// ---------------------------------------------------------------------------
enum class AuditIncompleteKind {
    CallbackLoss,
    JournalFailure,
    UnknownSend,
    ExternalCoverageGap,
    Manual
};
[[nodiscard]] std::string_view audit_incomplete_kind_name(AuditIncompleteKind) noexcept;

struct AuditIncompleteFact {
    std::uint32_t schema_version{evidence_schema_version};
    bool active{};
    AuditIncompleteKind kind{AuditIncompleteKind::CallbackLoss};
    RunId run;
    JournalIdentity journal;
    ExternalAccountIdentity account;
    TradingDay day;
    std::vector<InstrumentKey> contracts;
    std::uint64_t first_missing_ingress_sequence{};
    std::uint64_t last_missing_ingress_sequence{};
    std::uint64_t missing_count{};
    SourceSessionIdentity source_session;
    RecoveryEpoch recovery_epoch{};
    LossGeneration loss_generation{};
    GateLatchVersion latch_version{};
    LogicalTime first_observed_at{};
    LogicalTime last_observed_at{};
    bool range_known{};
    std::vector<std::string> related_unknown_send_ids;
    std::vector<std::string> evidence_refs;
    std::uint64_t resolved_through{};
    bool resolved{};
    bool historical{};
    bool manual_required{};
    bool operator==(const AuditIncompleteFact&) const = default;
};

struct AuditResolutionEvidence {
    std::uint32_t schema_version{evidence_schema_version};
    std::vector<std::string> coverage_refs;
    std::vector<std::string> certificate_candidate_refs;
    std::uint64_t resolved_through{};
    bool operator==(const AuditResolutionEvidence&) const = default;
};

[[nodiscard]] EvidenceError validate_audit_incomplete(
    const AuditIncompleteFact&) noexcept;
[[nodiscard]] EvidenceError validate_audit_transition(
    const AuditIncompleteFact& previous, const AuditIncompleteFact& next,
    const AuditResolutionEvidence& resolution) noexcept;
[[nodiscard]] EvidenceError validate_audit_loss_relationship(
    const AuditIncompleteFact&) noexcept;

// ---------------------------------------------------------------------------
// Certificate candidate (never an issued certificate or dispatch permission)
// ---------------------------------------------------------------------------
enum class CertificateCandidateStatus {
    NotIssuable,
    Incomplete,
    NeedsReview,
    Failed
};
[[nodiscard]] std::string_view certificate_candidate_status_name(
    CertificateCandidateStatus) noexcept;

struct ReplayEvidenceSummary {
    JournalIdentity journal;
    ReplayStatus status{ReplayStatus::Failed};
    ReplayFailure failure{ReplayFailure::InternalFailure};
    std::uint64_t last_verified_event_seq{};
    std::uint64_t last_applied_event_seq{};
    std::uint64_t canonical_size{};
    std::uint32_t canonical_crc32{};
    bool decisions_complete{};
    bool digest_coverage_complete{};
    bool durable_ack_not_reconstructible{true};
    bool external_truth_unverified{true};
};

struct CertificateValidationIssue {
    EvidenceError error{EvidenceError::None};
    std::string field;
    std::string detail;
    bool operator==(const CertificateValidationIssue&) const = default;
};

struct CertificateEvidenceSet {
    std::uint32_t schema_version{evidence_schema_version};
    std::string candidate_id;
    std::string candidate_version;
    RecoveryIdentityFact identity;
    ReplayEvidenceSummary replay;
    std::vector<QueryCoverageObservation> coverage;
    std::vector<OrderObservationFact> orders;
    std::vector<TradeObservationFact> trades;
    std::vector<PositionObservationFact> positions;
    std::vector<FundsObservationFact> funds;
    std::vector<UnknownSendFact> unknown_sends;
    AuditIncompleteFact audit;
    std::uint64_t validated_core_sequence{};
    std::uint64_t validated_ingress_fence{};
    std::string profile_version;
    std::vector<std::string> raw_evidence_refs;
};

struct CertificateCandidate {
    std::uint32_t schema_version{evidence_schema_version};
    std::string candidate_id;
    std::string candidate_version;
    CertificateCandidateStatus status{CertificateCandidateStatus::NotIssuable};
    CertificateEvidenceSet evidence;
    std::vector<CertificateValidationIssue> issues;
};

[[nodiscard]] CertificateCandidate evaluate_certificate_candidate(
    const CertificateEvidenceSet&);
// No R3-B0 candidate can be issued; no Ready/DispatchEligible token exists.
[[nodiscard]] constexpr bool certificate_candidate_issuable(
    CertificateCandidateStatus) noexcept { return false; }

} // namespace r3b0
} // namespace p03

