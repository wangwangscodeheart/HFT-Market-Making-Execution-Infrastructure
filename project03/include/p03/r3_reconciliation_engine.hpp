#pragma once
// R3-B2 reconciliation engine. It is an independent, read-only consumer of an
// R2 verified internal projection plus B1 external observations. It never
// mutates CoreLoop/Journal/OMS, never issues a certificate, and never grants
// ReadyPaused or dispatch eligibility.
#include "p03/core_replay.hpp"
#include "p03/ledger.hpp"
#include "p03/oms.hpp"
#include "p03/positions.hpp"
#include "p03/r3_external_fact_reader.hpp"
#include "p03/r3b0_recovery_evidence.hpp"
#include "p03/types.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p03 {
namespace r3 {
using r3b0::EvidenceError;

enum class ReconciliationStatus { Reconciled, NeedsReview, Failed };
enum class ReconciliationDomain {
    Internal,
    Identity,
    Coverage,
    Orders,
    Trades,
    Positions,
    Funds,
    UnknownSend,
    Audit,
    KillLatch
};
enum class DomainStatus { Consistent, NeedsReview, Failed };

[[nodiscard]] std::string_view reconciliation_status_name(ReconciliationStatus) noexcept;
[[nodiscard]] std::string_view reconciliation_domain_name(ReconciliationDomain) noexcept;
[[nodiscard]] std::string_view domain_status_name(DomainStatus) noexcept;

struct InternalOrderSnapshot {
    OrderId id;
    ReservationId reservation;
    std::optional<ClientOrderId> client_id;
    StrategyId strategy;
    OrderIntent intent;
    Lots booked{};
    QuantityParts parts;
    ExecutionState execution{ExecutionState::Created};
    CancelState cancel{CancelState::None};
    Consistency consistency{Consistency::InSync};
    std::optional<ExternalOrderIdentity> external_identity;
};

struct InternalTradeSnapshot {
    Trade trade;
    LedgerDisposition disposition{LedgerDisposition::Normal};
};

struct InternalPositionSnapshot {
    PositionAnchor anchor;
    InstrumentKey contract;
    std::array<Lots, 4> booked{};
    std::array<Lots, 4> frozen{};
};

struct InternalFundsSnapshot {
    bool observation_present{};
    Money external_available{};
    std::uint64_t position_epoch{};
    FundsView view;
    std::optional<Money> balance;
    std::optional<Money> available;
    std::optional<Money> margin;
    std::optional<Money> frozen;
    std::string currency;
    std::uint32_t currency_scale{};
    std::uint64_t funds_version{};
};

struct ReconciliationInternalSnapshot {
    bool available{};
    ReplayStatus replay_status{ReplayStatus::Failed};
    ReplayFailure replay_failure{ReplayFailure::InternalFailure};
    JournalIdentity journal;
    RunId run;
    std::uint64_t marker_run_id{};
    std::uint64_t instance{};
    TradingDay day;
    std::string account;
    InstrumentKey contract;
    std::uint32_t config_digest{};
    std::uint64_t recovery_epoch{};
    std::uint64_t loss_generation{};
    std::uint64_t latch_version{};
    std::uint64_t last_event_seq{};
    std::uint64_t last_core_sequence{};
    std::uint64_t last_ingress_sequence{};
    std::uint64_t canonical_size{};
    std::uint32_t canonical_crc32{};
    bool decisions_complete{};
    bool digest_coverage_complete{};
    std::vector<InternalOrderSnapshot> orders;
    std::vector<InternalTradeSnapshot> trades;
    InternalPositionSnapshot position;
    std::vector<InternalPositionSnapshot> positions;
    std::vector<InstrumentKey> contracts;
    InternalFundsSnapshot funds;
    RuntimeFaultState fault;
    CoreMode mode{CoreMode::Ready};
    bool unknown_exposure{};
    bool risk_deficit{};
    std::uint64_t evidence_loss_count{};
};

[[nodiscard]] ReconciliationInternalSnapshot make_internal_snapshot(
    const ReplayResult& replay, const r3b0::RecoveryIdentityFact& identity);

struct ExternalCoverageAcceptance {
    bool accepted{};
    std::string basis;
    EvidenceOrigin origin{EvidenceOrigin::Unverified};
    std::uint64_t version{};
    bool operator==(const ExternalCoverageAcceptance&) const = default;
};

struct ReconciliationIssue {
    EvidenceError error{EvidenceError::None};
    ReconciliationDomain domain{ReconciliationDomain::Internal};
    std::string field;
    std::string detail;
    bool blocking{};
};

struct ReconciliationDomainResult {
    ReconciliationDomain domain{ReconciliationDomain::Internal};
    DomainStatus status{DomainStatus::NeedsReview};
    std::vector<ReconciliationIssue> issues;
};

struct ReconciliationRequest {
    ReconciliationInternalSnapshot internal;
    r3b0::RecoveryIdentityFact identity;
    ExternalFactReadResult external;
    ExternalCoverageAcceptance coverage_acceptance;
    std::vector<r3b0::UnknownSendFact> unknown_sends;
    r3b0::AuditIncompleteFact audit;
    bool kill_active{};
    GateLatchVersion latch_version{};
};

struct ReconciliationResult {
    ReconciliationStatus status{ReconciliationStatus::NeedsReview};
    std::vector<ReconciliationDomainResult> domains;
    std::vector<ReconciliationIssue> issues;
    std::size_t blocking_issue_count{};
    std::size_t review_issue_count{};
    bool synthetic_evidence{};
    bool production_trust_available{false};
    bool external_coverage_accepted{};
};

[[nodiscard]] ReconciliationResult reconcile(const ReconciliationRequest&);

} // namespace r3
} // namespace p03

