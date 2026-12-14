#pragma once
// R3-B1 read adapter. It synchronously consumes a read-only external fact
// response, validates it with R3-B0 contracts, and returns coverage/evidence
// status. It never performs I/O, starts threads, sends orders, or proves real
// external truth.
#include "p03/r3b0_recovery_evidence.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace p03 {
namespace r3 {
using r3b0::CoverageBoundaryRelation;
using r3b0::EvidenceError;
using r3b0::FundsObservationFact;
using r3b0::OrderObservationFact;
using r3b0::PositionObservationFact;
using r3b0::QueryCoverageObservation;
using r3b0::TradeObservationFact;
using r3b0::UnknownSendFact;

enum class ExternalFactReadStatus {
    NotQueried,
    InvalidRequest,
    QueryFailed,
    Empty,
    Partial,
    CoverageUnknown,
    Conflict,
    InvalidEvidence,
    ResourceFailure,
    FactsValidated
};
[[nodiscard]] std::string_view external_fact_read_status_name(
    ExternalFactReadStatus) noexcept;

struct ExternalFactRequest {
    r3b0::RecoveryIdentityFact identity;
    QueryId query;
    std::vector<QueryEvidenceKind> kinds{QueryEvidenceKind::Orders, QueryEvidenceKind::Trades,
                                         QueryEvidenceKind::Positions, QueryEvidenceKind::Funds};
    std::string expected_account;
    TradingDay expected_day;
    std::vector<InstrumentKey> contracts;
    std::uint64_t observation_version{};
    std::size_t max_items{256};
};

struct ExternalFactResponse {
    bool query_executed{true};
    Error source_error{Error::None};
    EvidenceOrigin origin{EvidenceOrigin::LocalFixture};
    std::vector<QueryCoverageObservation> coverages;
    std::vector<r3b0::OrderObservationFact> orders;
    std::vector<r3b0::TradeObservationFact> trades;
    std::vector<r3b0::PositionObservationFact> positions;
    std::vector<r3b0::FundsObservationFact> funds;
    std::vector<r3b0::UnknownSendFact> unknown_sends;
};

struct ExternalFactIssue {
    EvidenceError error{EvidenceError::None};
    std::string field;
    std::string detail;
};

struct ExternalFactReadResult {
    ExternalFactReadStatus status{ExternalFactReadStatus::NotQueried};
    bool query_executed{};
    bool query_completed{};
    bool empty_response{};
    bool synthetic_source{};
    bool all_coverages_query_completed{};
    bool all_facts_valid{};
    bool has_open_unknown_send{};
    bool has_conflict{};
    CoverageBoundaryRelation boundary_relation{CoverageBoundaryRelation::Invalid};
    std::vector<QueryCoverageObservation> coverages;
    std::vector<r3b0::OrderObservationFact> orders;
    std::vector<r3b0::TradeObservationFact> trades;
    std::vector<r3b0::PositionObservationFact> positions;
    std::vector<r3b0::FundsObservationFact> funds;
    std::vector<r3b0::UnknownSendFact> unknown_sends;
    std::vector<ExternalFactIssue> issues;
    std::size_t duplicate_trade_count{};
    std::size_t conflicting_trade_count{};
    std::size_t matched_trade_count{};
};

struct ExternalFactReaderLimits {
    std::size_t max_coverages{16};
    std::size_t max_orders{256};
    std::size_t max_trades{256};
    std::size_t max_positions{256};
    std::size_t max_funds{64};
    std::size_t max_unknown_sends{64};
};

using ExternalFactQuery = std::function<ExternalFactResponse(const ExternalFactRequest&)>;

class ExternalFactReader {
public:
    explicit ExternalFactReader(ExternalFactQuery query,
                                ExternalFactReaderLimits limits = {})
        : query_(std::move(query)), limits_(limits) {}
    [[nodiscard]] ExternalFactReadResult read(const ExternalFactRequest&) const;

private:
    ExternalFactQuery query_;
    ExternalFactReaderLimits limits_;
};

[[nodiscard]] bool synthetic_origin(EvidenceOrigin) noexcept;

} // namespace r3
} // namespace p03


