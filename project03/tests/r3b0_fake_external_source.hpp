#pragma once
// R3-B0 deterministic fake external source for evidence-shape and fail-closed
// tests. It has no network, no CTP, no threads, no send/cancel methods and no
// production trust. Every result is synthetic test evidence only.
#include "p03/r3b0_recovery_evidence.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace p03 {
namespace r3b0 {
namespace fake {

enum class FakeScenario {
    NormalComplete,
    EmptyResponse,
    QueryFailure,
    PartialResponse,
    StateChangeDuringQuery,
    DuplicateTrade,
    ConflictingTrade,
    UnknownOrder,
    UnknownSend,
    AccountMismatch,
    DayMismatch,
    CoverageInsufficient,
    MissingPages,
    ObservationOrderConflict,
    PositionFundsInconsistent,
    FundsMissingBalance,
    FundsMissingMargin,
    FundsMissingFrozen
};

[[nodiscard]] inline std::string_view fake_scenario_name(FakeScenario scenario) noexcept {
    switch (scenario) {
    case FakeScenario::NormalComplete: return "NormalComplete";
    case FakeScenario::EmptyResponse: return "EmptyResponse";
    case FakeScenario::QueryFailure: return "QueryFailure";
    case FakeScenario::PartialResponse: return "PartialResponse";
    case FakeScenario::StateChangeDuringQuery: return "StateChangeDuringQuery";
    case FakeScenario::DuplicateTrade: return "DuplicateTrade";
    case FakeScenario::ConflictingTrade: return "ConflictingTrade";
    case FakeScenario::UnknownOrder: return "UnknownOrder";
    case FakeScenario::UnknownSend: return "UnknownSend";
    case FakeScenario::AccountMismatch: return "AccountMismatch";
    case FakeScenario::DayMismatch: return "DayMismatch";
    case FakeScenario::CoverageInsufficient: return "CoverageInsufficient";
    case FakeScenario::MissingPages: return "MissingPages";
    case FakeScenario::ObservationOrderConflict: return "ObservationOrderConflict";
    case FakeScenario::PositionFundsInconsistent: return "PositionFundsInconsistent";
    case FakeScenario::FundsMissingBalance: return "FundsMissingBalance";
    case FakeScenario::FundsMissingMargin: return "FundsMissingMargin";
    case FakeScenario::FundsMissingFrozen: return "FundsMissingFrozen";
    }
    return "InvalidScenario";
}

struct FakeConfig {
    std::string account{"acct"};
    std::string environment{"LOCAL"};
    std::string broker{"FakeBroker"};
    TradingDay day{20261206};
    InstrumentKey contract{"SHFE", "rb2701"};
    std::vector<InstrumentKey> contracts;
    std::string source{"fake.external"};
    std::string session{"fake-session-1"};
    std::uint64_t session_epoch{1};
    std::string profile{"p03.r3b0.fake.v1"};
    std::string config_id{"p03.r3b0.fake.config.v1"};
    std::uint32_t config_crc32{0x12345678U};
    std::uint64_t instance{7};
    std::string run{"fake-run-1"};
    std::uint64_t query_instance{1};
    std::uint64_t query_serial{1};
    std::uint64_t recovery_epoch{1};
    std::uint64_t loss_generation{};
    std::uint64_t latch_version{};
    std::uint64_t observation_version{1};
    std::uint64_t revision_begin{1};
    std::uint64_t revision_end{1};
};

struct FakeResponse {
    FakeScenario scenario{FakeScenario::NormalComplete};
    std::vector<QueryCoverageObservation> coverages;
    std::vector<OrderObservationFact> orders;
    std::vector<TradeObservationFact> trades;
    std::vector<PositionObservationFact> positions;
    std::vector<FundsObservationFact> funds;
    std::vector<UnknownSendFact> unknown_sends;
    bool state_changed{};
    bool synthetic_only{true};
    bool external_network_used{};
    bool ctp_used{};
    bool can_send_order{};
    bool can_cancel_order{};
};

class FakeExternalSource {
public:
    explicit FakeExternalSource(FakeConfig config = {}, FakeScenario scenario = FakeScenario::NormalComplete)
        : config_(std::move(config)), scenario_(scenario) {}

    void set_scenario(FakeScenario scenario) noexcept { scenario_ = scenario; }
    [[nodiscard]] FakeScenario scenario() const noexcept { return scenario_; }
    [[nodiscard]] const FakeConfig& config() const noexcept { return config_; }

    [[nodiscard]] RecoveryIdentityFact identity() const {
        RecoveryIdentityFact value;
        value.provenance = IdentityProvenance::JournalSelfReported;
        value.journal = JournalIdentity{JournalId{"p03.journal." + std::to_string(config_.instance)},
                                        WriterEpoch{1}};
        value.run = RunId{config_.run};
        value.instance = config_.instance;
        value.day = config_.day;
        value.contract = config_.contract;
        value.config = CoreConfigIdentity{config_.config_id, config_.config_crc32, config_.profile};
        value.recovery_epoch = RecoveryEpoch{config_.recovery_epoch};
        value.loss_generation = LossGeneration{config_.loss_generation};
        value.latch_version = GateLatchVersion{config_.latch_version};
        value.account = ExternalAccountIdentity{config_.account, config_.environment, config_.broker};
        value.external_session = SourceSessionIdentity{config_.source, config_.session,
                                                       config_.session_epoch};
        return value;
    }

    [[nodiscard]] FakeResponse query() const {
        FakeResponse response;
        response.scenario = scenario_;
        response.state_changed = scenario_ == FakeScenario::StateChangeDuringQuery;
        response.synthetic_only = true;
        response.external_network_used = false;
        response.ctp_used = false;
        response.can_send_order = false;
        response.can_cancel_order = false;

        const auto end = [this]() {
            switch (scenario_) {
            case FakeScenario::QueryFailure: return QueryEndStatus::Failed;
            case FakeScenario::PartialResponse:
            case FakeScenario::MissingPages: return QueryEndStatus::Incomplete;
            default: return QueryEndStatus::Complete;
            }
        }();
        const auto boundary = [this]() {
            if (scenario_ == FakeScenario::StateChangeDuringQuery ||
                scenario_ == FakeScenario::CoverageInsufficient) {
                return CoverageBoundaryMethod::Unknown;
            }
            return CoverageBoundaryMethod::SimRevisionWithLosslessTail;
        }();
        const auto expected_pages = [this]() -> std::optional<std::uint64_t> {
            if (scenario_ == FakeScenario::PartialResponse ||
                scenario_ == FakeScenario::MissingPages) {
                return std::uint64_t{2};
            }
            if (scenario_ == FakeScenario::NormalComplete ||
                scenario_ == FakeScenario::EmptyResponse ||
                scenario_ == FakeScenario::StateChangeDuringQuery ||
                scenario_ == FakeScenario::CoverageInsufficient ||
                scenario_ == FakeScenario::DuplicateTrade ||
                scenario_ == FakeScenario::ConflictingTrade ||
                scenario_ == FakeScenario::UnknownOrder ||
                scenario_ == FakeScenario::UnknownSend ||
                scenario_ == FakeScenario::AccountMismatch ||
                scenario_ == FakeScenario::DayMismatch ||
                scenario_ == FakeScenario::ObservationOrderConflict ||
                scenario_ == FakeScenario::PositionFundsInconsistent) {
                return std::uint64_t{1};
            }
            return std::nullopt;
        }();
        const auto received_pages = [this, expected_pages]() {
            if (!expected_pages) return std::uint64_t{};
            if (scenario_ == FakeScenario::PartialResponse ||
                scenario_ == FakeScenario::MissingPages) {
                return std::uint64_t{1};
            }
            return *expected_pages;
        }();
        const std::vector<std::string> missing = [this]() {
            if (scenario_ == FakeScenario::PartialResponse) return std::vector<std::string>{"page-2"};
            if (scenario_ == FakeScenario::CoverageInsufficient) return std::vector<std::string>{"coverage-gap"};
            return std::vector<std::string>{};
        }();
        const auto query_error = [this]() {
            return scenario_ == FakeScenario::QueryFailure ? Error::InjectedFailure : Error::None;
        }();

        for (std::size_t index = 0; index < 4; ++index) {
            const auto kind = static_cast<QueryEvidenceKind>(index);
            response.coverages.push_back(make_coverage(kind, end, boundary, expected_pages,
                                                       received_pages, missing, query_error));
        }

        if (scenario_ == FakeScenario::EmptyResponse || scenario_ == FakeScenario::QueryFailure) {
            return response;
        }

        const bool account_mismatch = scenario_ == FakeScenario::AccountMismatch;
        const bool day_mismatch = scenario_ == FakeScenario::DayMismatch;
        const auto observation_account = account_mismatch ? std::string{"other-account"} : config_.account;
        const auto observation_day = day_mismatch ? TradingDay{20261207} : config_.day;

        const auto order_coverage = response.coverages[0].fact.identity;
        const auto trade_coverage = response.coverages[1].fact.identity;
        const auto position_coverage = response.coverages[2].fact.identity;
        const auto funds_coverage = response.coverages[3].fact.identity;

        response.orders.push_back(make_order(observation_account, observation_day, 1, true, true,
                                             order_coverage));
        response.trades.push_back(make_trade(observation_account, observation_day, "trade-1", 1, 1,
                                             trade_coverage));
        for (const auto& contract : all_contracts()) {
            response.positions.push_back(make_position(observation_account, observation_day,
                                                       contract, position_coverage));
        }
        response.funds.push_back(make_funds(observation_account, observation_day, funds_coverage));

        if (scenario_ == FakeScenario::DuplicateTrade) {
            response.trades.push_back(make_trade(observation_account, observation_day, "trade-1", 1, 1,
                                                 trade_coverage));
        } else if (scenario_ == FakeScenario::ConflictingTrade) {
            response.trades.push_back(make_trade(observation_account, observation_day, "trade-1", 2, 1,
                                                 trade_coverage));
        } else if (scenario_ == FakeScenario::UnknownOrder) {
            response.orders.push_back(make_order(observation_account, observation_day, 2, false, true,
                                                 order_coverage));
        } else if (scenario_ == FakeScenario::ObservationOrderConflict) {
            auto first = make_order(observation_account, observation_day, 2, true, true, order_coverage);
            auto second = make_order(observation_account, observation_day, 1, true, true, order_coverage);
            response.orders = {first, second};
        } else if (scenario_ == FakeScenario::PositionFundsInconsistent) {
            response.funds.front().balance = 1'000;
            response.funds.front().available = 1'000;
            response.funds.front().margin = 2'000;
            response.funds.front().frozen = 0;
        } else if (scenario_ == FakeScenario::UnknownSend) {
            response.unknown_sends.push_back(make_unknown_send(order_coverage));
        }
        return response;
    }

private:
    [[nodiscard]] std::vector<InstrumentKey> all_contracts() const {
        return config_.contracts.empty() ? std::vector<InstrumentKey>{config_.contract}
                                             : config_.contracts;
    }

    [[nodiscard]] SourceSessionIdentity source_session() const {
        return SourceSessionIdentity{config_.source, config_.session, config_.session_epoch};
    }

    [[nodiscard]] ObservationMetadata metadata(std::uint64_t end_time) const {
        ObservationMetadata value;
        value.source = config_.source;
        value.profile = config_.profile;
        value.scope = "fake.scope";
        value.currency = "CNY";
        value.request_begin = 1;
        value.response_end = end_time;
        return value;
    }

    [[nodiscard]] QueryCoverageObservation make_coverage(
        QueryEvidenceKind kind, QueryEndStatus end, CoverageBoundaryMethod boundary,
        std::optional<std::uint64_t> expected_pages, std::uint64_t received_pages,
        const std::vector<std::string>& missing, Error query_error) const {
        QueryCoverageFact fact;
        fact.identity.run = RunId{config_.run};
        fact.identity.account = config_.account;
        fact.identity.query = QueryId{config_.query_instance,
                                      config_.query_serial + static_cast<std::uint64_t>(kind)};
        fact.identity.recovery_epoch = RecoveryEpoch{config_.recovery_epoch};
        fact.identity.loss_generation = LossGeneration{config_.loss_generation};
        fact.identity.source_session = source_session();
        fact.scope.contracts = ContractCoverage::ExplicitContracts;
        fact.scope.instruments = all_contracts();
        fact.scope.first_day = config_.day;
        fact.scope.last_day = config_.day;
        fact.scope.kind = kind;
        if (kind == QueryEvidenceKind::Orders) {
            fact.scope.orders = OrderCoverage::ActiveAndApplicableTerminal;
        } else if (kind == QueryEvidenceKind::Trades) {
            fact.scope.trade_identity_scope = "fake.trade.scope.v1";
        }
        fact.profile_version = config_.profile;
        fact.boundary = boundary;
        fact.end = end;
        fact.expected_pages = expected_pages;
        fact.received_pages = received_pages;
        fact.missing_items = missing;
        fact.raw_evidence_refs = {"fake://evidence"};

        QueryCoverageObservation observation;
        observation.fact = std::move(fact);
        observation.metadata = metadata(scenario_ == FakeScenario::StateChangeDuringQuery
                                            ? config_.revision_end : config_.revision_begin);
        observation.origin = EvidenceOrigin::LocalFixture;
        observation.observation_version = config_.observation_version;
        observation.query_error = query_error;
        observation.absence_semantics_proven = false;
        return observation;
    }

    [[nodiscard]] OrderObservationFact make_order(
        const std::string& account, TradingDay day, std::uint64_t sequence, bool has_local,
        bool has_external, const QueryCoverageIdentity& coverage) const {
        OrderObservationFact order;
        if (has_local) order.local_order = OrderId{config_.instance, sequence};
        if (has_external) {
            ExternalOrderIdentity external;
            external.exchange = config_.contract.exchange;
            external.order_system_id = "sys-" + std::to_string(sequence);
            external.front_id = 1;
            external.session_id = 1;
            external.order_ref = "ref-" + std::to_string(sequence);
            order.external_order = std::move(external);
        }
        order.account = account;
        order.instrument = config_.contract.instrument;
        order.day = day;
        order.status = ExternalOrderStatus::Working;
        order.cumulative_filled = 0;
        order.remaining = 1;
        order.original_quantity = 1;
        order.cancel_state = CancelState::None;
        order.source_session = source_session();
        order.origin = EvidenceOrigin::LocalFixture;
        order.observation_sequence = sequence;
        order.observed_at = sequence;
        order.coverage = coverage;
        order.observation_version = config_.observation_version;
        order.metadata = metadata(config_.revision_begin);
        return order;
    }

    [[nodiscard]] TradeObservationFact make_trade(
        const std::string& account, TradingDay day, std::string trade_id, Lots quantity,
        std::uint64_t sequence, const QueryCoverageIdentity& coverage) const {
        TradeObservationFact trade;
        trade.key.account = account;
        trade.key.day = day;
        trade.key.exchange = config_.contract.exchange;
        trade.key.scope = "fake.trade.scope.v1";
        trade.key.trade_id = std::move(trade_id);
        trade.local_order = OrderId{config_.instance, 1};
        trade.instrument = config_.contract.instrument;
        trade.side = Side::Buy;
        trade.offset = Offset::Open;
        trade.quantity = quantity;
        trade.price = 4000;
        trade.source_session = source_session();
        trade.origin = EvidenceOrigin::LocalFixture;
        trade.observation_sequence = sequence;
        trade.observed_at = sequence;
        trade.coverage = coverage;
        trade.observation_version = config_.observation_version;
        trade.metadata = metadata(config_.revision_begin);
        return trade;
    }

    [[nodiscard]] PositionObservationFact make_position(
        const std::string& account, TradingDay day, const InstrumentKey& contract,
        const QueryCoverageIdentity& coverage) const {
        PositionObservationFact position;
        position.presence = ObservationPresence::Observed;
        position.account = ExternalAccountIdentity{account, config_.environment, config_.broker};
        position.day = day;
        position.contract = contract;
        position.booked = {1, 0, 0, 0};
        position.frozen = {0, 0, 0, 0};
        position.in_transit = {0, 0, 0, 0};
        position.source_session = source_session();
        position.origin = EvidenceOrigin::LocalFixture;
        position.observation_sequence = 1;
        position.observed_at = 1;
        position.coverage = coverage;
        position.observation_version = config_.observation_version;
        position.metadata = metadata(config_.revision_begin);
        return position;
    }

    [[nodiscard]] FundsObservationFact make_funds(
        const std::string& account, TradingDay day, const QueryCoverageIdentity& coverage) const {
        FundsObservationFact funds;
        funds.presence = ObservationPresence::Observed;
        funds.account = ExternalAccountIdentity{account, config_.environment, config_.broker};
        funds.day = day;
        funds.position_epoch = 1;
        funds.currency = "CNY";
        funds.currency_scale = 2;
        funds.balance = 10'000;
        funds.available = 9'000;
        funds.margin = 1'000;
        funds.frozen = 0;
        funds.has_balance = scenario_ != FakeScenario::FundsMissingBalance;
        funds.has_margin = scenario_ != FakeScenario::FundsMissingMargin;
        funds.has_frozen = scenario_ != FakeScenario::FundsMissingFrozen;
        funds.has_available = true;
        funds.source_session = source_session();
        funds.origin = EvidenceOrigin::LocalFixture;
        funds.observation_sequence = 1;
        funds.observed_at = 1;
        funds.coverage = coverage;
        funds.observation_version = config_.observation_version;
        funds.metadata = metadata(config_.revision_begin);
        return funds;
    }

    [[nodiscard]] UnknownSendFact make_unknown_send(
        const QueryCoverageIdentity& coverage) const {
        UnknownSendFact fact;
        fact.kind = UnknownSendKind::NewOrder;
        fact.order = OrderId{config_.instance, 1};
        fact.command = CommandId{config_.instance, 1};
        fact.reservation = ReservationId{config_.instance, 1};
        fact.run = RunId{config_.run};
        fact.journal = JournalIdentity{JournalId{"p03.journal." + std::to_string(config_.instance)},
                                       WriterEpoch{1}};
        fact.acknowledged_prefix = JournalSequence{1};
        fact.journal_prefix_confirmed = true;
        fact.may_have_been_sent = true;
        fact.external_exists = std::nullopt;
        fact.coverage = coverage;
        fact.reason = UnknownSendReason::NoExternalConfirmation;
        fact.state = UnknownSendState::Open;
        fact.manual_review_required = true;
        fact.first_unknown_at = 1;
        fact.observation_version = config_.observation_version;
        return fact;
    }

    FakeConfig config_;
    FakeScenario scenario_;
};

} // namespace fake
} // namespace r3b0
} // namespace p03



