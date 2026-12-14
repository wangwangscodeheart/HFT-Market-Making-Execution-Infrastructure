#include "p03/r3_external_fact_reader.hpp"
#include <algorithm>
#include <array>
#include <exception>
#include <utility>

namespace p03 {
namespace r3 {
using namespace r3b0;
namespace {

bool text_ok(std::string_view value) noexcept {
    return !value.empty() && value.size() <= max_text_bytes;
}

void add_issue(ExternalFactReadResult& result, EvidenceError error, std::string field,
               std::string detail) {
    result.issues.push_back(ExternalFactIssue{error, std::move(field), std::move(detail)});
}

std::optional<InstrumentKey> contract_for_instrument(
    const std::vector<InstrumentKey>& contracts, std::string_view instrument) noexcept {
    for (const auto& contract : contracts) {
        if (contract.instrument == instrument) return contract;
    }
    return std::nullopt;
}

const QueryCoverageObservation* find_coverage(
    const std::vector<QueryCoverageObservation>& coverages, QueryEvidenceKind kind) noexcept {
    for (const auto& coverage : coverages) {
        if (coverage.fact.scope.kind == kind) return &coverage;
    }
    return nullptr;
}

bool scope_contains(const QueryCoverageObservation& coverage, TradingDay day,
                    const InstrumentKey& contract) noexcept {
    if (day < coverage.fact.scope.first_day || day > coverage.fact.scope.last_day) return false;
    if (coverage.fact.scope.contracts == ContractCoverage::ExplicitContracts) {
        return std::find(coverage.fact.scope.instruments.begin(),
                         coverage.fact.scope.instruments.end(), contract) !=
            coverage.fact.scope.instruments.end();
    }
    return coverage.fact.scope.instruments.empty();
}

bool scope_contains_account_day(const QueryCoverageObservation& coverage,
                                std::string_view account, TradingDay day) noexcept {
    return coverage.fact.identity.account == account &&
        day >= coverage.fact.scope.first_day && day <= coverage.fact.scope.last_day;
}

bool coverage_epoch_compatible(const QueryCoverageObservation& left,
                               const QueryCoverageObservation& right) noexcept {
    return left.fact.identity.account == right.fact.identity.account &&
        left.fact.identity.run == right.fact.identity.run &&
        left.fact.identity.recovery_epoch == right.fact.identity.recovery_epoch &&
        left.fact.identity.loss_generation == right.fact.identity.loss_generation &&
        left.fact.identity.source_session == right.fact.identity.source_session &&
        left.fact.profile_version == right.fact.profile_version &&
        left.fact.scope.first_day == right.fact.scope.first_day &&
        left.fact.scope.last_day == right.fact.scope.last_day &&
        left.fact.boundary == right.fact.boundary;
}

bool identity_matches_coverage(const RecoveryIdentityFact& identity,
                               const QueryCoverageObservation& coverage) noexcept {
    return coverage.fact.identity.account == identity.account.account &&
        coverage.fact.identity.run == identity.run &&
        coverage.fact.identity.recovery_epoch == identity.recovery_epoch &&
        coverage.fact.identity.loss_generation == identity.loss_generation &&
        coverage.fact.identity.source_session == identity.external_session &&
        coverage.fact.profile_version == identity.config.profile_version;
}

bool presence_incomplete(const QueryCoverageObservation& coverage) noexcept {
    return assess_query_coverage(coverage) != QueryCoverageAssessment::QueryCompleted;
}

} // namespace

std::string_view external_fact_read_status_name(ExternalFactReadStatus status) noexcept {
    switch (status) {
    case ExternalFactReadStatus::NotQueried: return "NotQueried";
    case ExternalFactReadStatus::InvalidRequest: return "InvalidRequest";
    case ExternalFactReadStatus::QueryFailed: return "QueryFailed";
    case ExternalFactReadStatus::Empty: return "Empty";
    case ExternalFactReadStatus::Partial: return "Partial";
    case ExternalFactReadStatus::CoverageUnknown: return "CoverageUnknown";
    case ExternalFactReadStatus::Conflict: return "Conflict";
    case ExternalFactReadStatus::InvalidEvidence: return "InvalidEvidence";
    case ExternalFactReadStatus::ResourceFailure: return "ResourceFailure";
    case ExternalFactReadStatus::FactsValidated: return "FactsValidated";
    }
    return "InvalidStatus";
}

bool synthetic_origin(EvidenceOrigin origin) noexcept {
    return origin == EvidenceOrigin::LocalFixture || origin == EvidenceOrigin::LocalSimulator;
}

ExternalFactReadResult ExternalFactReader::read(const ExternalFactRequest& request) const {
    ExternalFactReadResult result;
    if (!query_) {
        result.status = ExternalFactReadStatus::InvalidRequest;
        add_issue(result, EvidenceError::MissingRequired, "query", "reader has no query function");
        return result;
    }
    if (validate_recovery_identity(request.identity) != EvidenceError::None) {
        result.status = ExternalFactReadStatus::InvalidRequest;
        add_issue(result, EvidenceError::InvalidInput, "identity", "invalid recovery identity");
        return result;
    }
    if (!request.query.valid() || request.kinds.empty() ||
        request.kinds.size() > request.max_items || request.contracts.empty() ||
        !request.expected_day.valid() || !text_ok(request.expected_account) ||
        request.observation_version == 0) {
        result.status = ExternalFactReadStatus::InvalidRequest;
        add_issue(result, EvidenceError::MissingRequired, "request", "invalid query request");
        return result;
    }
    std::array<bool, 4> seen_kinds{};
    for (const auto& kind : request.kinds) {
        const auto index = static_cast<std::size_t>(kind);
        if (index >= seen_kinds.size() || seen_kinds[index]) {
            result.status = ExternalFactReadStatus::InvalidRequest;
            add_issue(result, EvidenceError::InvalidInput, "kinds", "duplicate or invalid kind");
            return result;
        }
        seen_kinds[index] = true;
    }
    if (request.contracts.size() > request.max_items) {
        result.status = ExternalFactReadStatus::ResourceFailure;
        add_issue(result, EvidenceError::TooLarge, "contracts", "contract list too large");
        return result;
    }

    ExternalFactResponse response;
    try {
        response = query_(request);
    } catch (const std::bad_alloc&) {
        result.status = ExternalFactReadStatus::ResourceFailure;
        add_issue(result, EvidenceError::Overflow, "query", "allocation failure");
        return result;
    } catch (...) {
        result.status = ExternalFactReadStatus::QueryFailed;
        add_issue(result, EvidenceError::QueryFailed, "query", "query exception");
        return result;
    }

    result.query_executed = response.query_executed;
    result.synthetic_source = synthetic_origin(response.origin);
    if (!response.query_executed) {
        result.status = ExternalFactReadStatus::NotQueried;
        return result;
    }
    if (response.source_error != Error::None) {
        result.status = ExternalFactReadStatus::QueryFailed;
        add_issue(result, EvidenceError::QueryFailed, "source_error", std::string(error_name(response.source_error)));
        return result;
    }
    if (response.coverages.size() > limits_.max_coverages ||
        response.orders.size() > limits_.max_orders ||
        response.trades.size() > limits_.max_trades ||
        response.positions.size() > limits_.max_positions ||
        response.funds.size() > limits_.max_funds ||
        response.unknown_sends.size() > limits_.max_unknown_sends) {
        result.status = ExternalFactReadStatus::ResourceFailure;
        add_issue(result, EvidenceError::TooLarge, "response", "response container exceeds limit");
        return result;
    }
    if (response.coverages.empty()) {
        result.status = ExternalFactReadStatus::InvalidEvidence;
        add_issue(result, EvidenceError::MissingRequired, "coverages", "no coverage evidence");
        return result;
    }

    bool invalid_evidence = false;
    bool conflict = false;
    bool query_failed = false;
    bool partial = false;
    bool coverage_unknown = false;
    bool all_query_completed = true;
    bool all_synthetic = synthetic_origin(response.origin);

    for (const auto& coverage : response.coverages) {
        const auto error = validate_query_coverage(coverage);
        if (error != EvidenceError::None) {
            invalid_evidence = true;
            add_issue(result, error, "coverage", "invalid coverage evidence");
            continue;
        }
        if (coverage.fact.identity.account != request.expected_account ||
            !identity_matches_coverage(request.identity, coverage)) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "coverage.identity", "mismatch");
        }
        for (const auto& contract : request.contracts) {
            if (!scope_contains(coverage, request.expected_day, contract)) {
                conflict = true;
                add_issue(result, EvidenceError::WrongIdentity, "coverage.scope", "contract/day missing");
                break;
            }
        }
        if (!synthetic_origin(coverage.origin)) all_synthetic = false;
        const auto assessment = assess_query_coverage(coverage);
        if (assessment == QueryCoverageAssessment::QueryFailed) {
            query_failed = true;
            all_query_completed = false;
        } else if (assessment == QueryCoverageAssessment::Incomplete) {
            partial = true;
            all_query_completed = false;
        } else if (assessment == QueryCoverageAssessment::CoverageUnknown ||
                   assessment == QueryCoverageAssessment::NeedsReview) {
            coverage_unknown = true;
            all_query_completed = false;
        }
    }
    if (!all_query_completed) {
        result.query_completed = false;
    } else {
        result.query_completed = true;
    }
    result.all_coverages_query_completed = all_query_completed;

    for (const auto& kind : request.kinds) {
        if (find_coverage(response.coverages, kind) == nullptr) {
            invalid_evidence = true;
            add_issue(result, EvidenceError::MissingRequired, "coverage.kind", "requested kind missing");
        }
    }

    for (std::size_t left = 0; left < response.coverages.size(); ++left) {
        for (std::size_t right = left + 1; right < response.coverages.size(); ++right) {
            if (!coverage_epoch_compatible(response.coverages[left], response.coverages[right])) {
                conflict = true;
                add_issue(result, EvidenceError::Conflict, "coverage.boundary",
                          "coverage epochs or boundary differ");
            }
        }
    }
    result.boundary_relation = conflict ? CoverageBoundaryRelation::Invalid
                                        : CoverageBoundaryRelation::CompatibleIdentityOnly;

    const auto* order_coverage = find_coverage(response.coverages, QueryEvidenceKind::Orders);
    const auto* trade_coverage = find_coverage(response.coverages, QueryEvidenceKind::Trades);
    const auto* position_coverage = find_coverage(response.coverages, QueryEvidenceKind::Positions);
    const auto* funds_coverage = find_coverage(response.coverages, QueryEvidenceKind::Funds);

    for (const auto& order : response.orders) {
        const auto error = validate_order_observation(order);
        if (error != EvidenceError::None) {
            invalid_evidence = true;
            add_issue(result, error, "order", "invalid order observation");
            continue;
        }
        if (order_coverage == nullptr) {
            invalid_evidence = true;
            add_issue(result, EvidenceError::MissingRequired, "order.coverage", "orders coverage missing");
            continue;
        }
        if (order.coverage && *order.coverage != order_coverage->fact.identity) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "order.coverage", "fact coverage identity mismatch");
        }
        const auto order_contract = contract_for_instrument(request.contracts, order.instrument);
        if (!order_contract) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "order.instrument", "not in requested universe");
        } else if (validate_observation_scope_against_coverage(
                       order.account, order.day, *order_contract, *order_coverage) !=
                   EvidenceError::None) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "order.scope", "account/day/contract mismatch");
        }
    }

    for (std::size_t index = 0; index < response.trades.size(); ++index) {
        const auto& trade = response.trades[index];
        const auto error = validate_trade_observation(trade);
        if (error != EvidenceError::None) {
            invalid_evidence = true;
            add_issue(result, error, "trade", "invalid trade observation");
            continue;
        }
        if (trade_coverage == nullptr) {
            invalid_evidence = true;
            add_issue(result, EvidenceError::MissingRequired, "trade.coverage", "trades coverage missing");
            continue;
        }
        if (trade.coverage && *trade.coverage != trade_coverage->fact.identity) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "trade.coverage", "fact coverage identity mismatch");
        }
        const auto trade_contract = contract_for_instrument(request.contracts, trade.instrument);
        if (!trade_contract) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "trade.instrument", "not in requested universe");
        } else if (validate_observation_scope_against_coverage(
                       trade.key.account, trade.key.day, *trade_contract, *trade_coverage) !=
                   EvidenceError::None) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "trade.scope", "account/day/contract mismatch");
        }
        for (std::size_t previous = 0; previous < index; ++previous) {
            const auto relation = compare_trade_observations(response.trades[previous], trade);
            if (relation == TradeObservationRelation::Identical) ++result.duplicate_trade_count;
            if (relation == TradeObservationRelation::Conflicting) {
                ++result.conflicting_trade_count;
                conflict = true;
                add_issue(result, EvidenceError::Conflict, "trade", "same key, different economic content");
            }
        }
    }

    bool has_not_queried_or_failed = false;
    for (const auto& position : response.positions) {
        const auto error = validate_position_observation(position);
        if (error != EvidenceError::None) {
            invalid_evidence = true;
            add_issue(result, error, "position", "invalid position observation");
            continue;
        }
        if (position.presence != ObservationPresence::Observed) {
            has_not_queried_or_failed = true;
        }
        if (position_coverage == nullptr) {
            invalid_evidence = true;
            add_issue(result, EvidenceError::MissingRequired, "position.coverage", "positions coverage missing");
            continue;
        }
        if (position.coverage && *position.coverage != position_coverage->fact.identity) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "position.coverage", "fact coverage identity mismatch");
        }
        if (position.presence == ObservationPresence::Observed &&
            validate_observation_scope_against_coverage(
                position.account.account, position.day, position.contract,
                *position_coverage) != EvidenceError::None) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "position.scope", "account/day/contract mismatch");
        }
    }

    for (const auto& funds : response.funds) {
        if (funds.presence == ObservationPresence::Observed &&
            (!funds.has_balance || !funds.has_available ||
             !funds.has_margin || !funds.has_frozen)) {
            has_not_queried_or_failed = true;
            add_issue(result, EvidenceError::MissingRequired, "funds.fields",
                      "required funds field missing");
            continue;
        }
        const auto error = validate_funds_observation(funds);
        if (error != EvidenceError::None) {
            invalid_evidence = true;
            add_issue(result, error, "funds", "invalid funds observation");
            continue;
        }
        if (funds.presence != ObservationPresence::Observed) {
            has_not_queried_or_failed = true;
        }
        if (funds_coverage == nullptr) {
            invalid_evidence = true;
            add_issue(result, EvidenceError::MissingRequired, "funds.coverage", "funds coverage missing");
            continue;
        }
        if (funds.coverage && *funds.coverage != funds_coverage->fact.identity) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "funds.coverage", "fact coverage identity mismatch");
        }
        if (funds.presence == ObservationPresence::Observed &&
            !scope_contains_account_day(*funds_coverage, funds.account.account, funds.day)) {
            conflict = true;
            add_issue(result, EvidenceError::WrongIdentity, "funds.scope", "account/day mismatch");
        }
    }

    for (const auto& unknown : response.unknown_sends) {
        const auto error = validate_unknown_send(unknown);
        if (error == EvidenceError::None || error == EvidenceError::NeedsReview) {
            result.has_open_unknown_send = true;
        } else {
            invalid_evidence = true;
            add_issue(result, error, "unknown_send", "invalid unknown-send fact");
        }
    }

    const auto check_sequence = [&](const std::vector<std::uint64_t>& sequences,
                                    const char* field) {
        if (sequences.empty()) return;
        const auto error = validate_observation_sequence(sequences);
        if (error == EvidenceError::OutOfOrder) {
            conflict = true;
            add_issue(result, error, field, "observation sequence moves backwards");
        }
    };
    std::vector<std::uint64_t> order_sequences;
    for (const auto& item : response.orders) order_sequences.push_back(item.observation_sequence);
    check_sequence(order_sequences, "order.sequence");
    std::vector<std::uint64_t> trade_sequences;
    for (const auto& item : response.trades) trade_sequences.push_back(item.observation_sequence);
    check_sequence(trade_sequences, "trade.sequence");
    std::vector<std::uint64_t> position_sequences;
    for (const auto& item : response.positions) position_sequences.push_back(item.observation_sequence);
    check_sequence(position_sequences, "position.sequence");
    std::vector<std::uint64_t> funds_sequences;
    for (const auto& item : response.funds) funds_sequences.push_back(item.observation_sequence);
    check_sequence(funds_sequences, "funds.sequence");

    result.empty_response = response.orders.empty() && response.trades.empty() &&
        response.positions.empty() && response.funds.empty() && response.unknown_sends.empty();
    result.all_facts_valid = !invalid_evidence && !conflict;
    result.has_conflict = conflict;
    result.query_completed = all_query_completed;
    result.synthetic_source = all_synthetic;

    if (invalid_evidence) {
        result.status = ExternalFactReadStatus::InvalidEvidence;
    } else if (query_failed) {
        result.status = ExternalFactReadStatus::QueryFailed;
    } else if (conflict) {
        result.status = ExternalFactReadStatus::Conflict;
    } else if (partial || has_not_queried_or_failed) {
        result.status = ExternalFactReadStatus::Partial;
    } else if (coverage_unknown) {
        result.status = ExternalFactReadStatus::CoverageUnknown;
    } else if (result.empty_response) {
        result.status = ExternalFactReadStatus::Empty;
    } else {
        result.status = ExternalFactReadStatus::FactsValidated;
    }

    result.coverages = std::move(response.coverages);
    result.orders = std::move(response.orders);
    result.trades = std::move(response.trades);
    result.positions = std::move(response.positions);
    result.funds = std::move(response.funds);
    result.unknown_sends = std::move(response.unknown_sends);
    return result;
}

} // namespace r3
} // namespace p03

