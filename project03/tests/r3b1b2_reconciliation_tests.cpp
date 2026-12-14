#include "test.hpp"
#include "r2b4b_common.hpp"
#include "r3b0_fake_external_source.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/core_replay.hpp"
#include "p03/journal_coordinator.hpp"
#include "p03/r3_external_fact_reader.hpp"
#include "p03/r3_reconciliation_engine.hpp"
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

using namespace p03;
using namespace p03::r3;
using namespace p03::r3b0;

namespace {

fake::FakeConfig fake_config() {
    fake::FakeConfig config;
    config.run = "1";
    config.account = "acct";
    config.environment = "LOCAL";
    config.broker = "FakeBroker";
    config.contract = InstrumentKey{"SHFE", "rb2701"};
    config.profile = "p03.r3b0.fake.v1";
    config.config_id = "p03.r3b0.fake.config.v1";
    config.config_crc32 = 0x12345678U;
    config.query_instance = 1;
    config.query_serial = 1;
    config.recovery_epoch = 1;
    config.loss_generation = 0;
    config.latch_version = 0;
    config.observation_version = 1;
    return config;
}

fake::FakeExternalSource source(fake::FakeScenario scenario =
                                    fake::FakeScenario::NormalComplete) {
    return fake::FakeExternalSource(fake_config(), scenario);
}

ExternalFactResponse response_from(const fake::FakeResponse& fake) {
    ExternalFactResponse response;
    response.query_executed = true;
    response.source_error = Error::None;
    response.origin = EvidenceOrigin::LocalFixture;
    response.coverages = fake.coverages;
    response.orders = fake.orders;
    response.trades = fake.trades;
    response.positions = fake.positions;
    response.funds = fake.funds;
    response.unknown_sends = fake.unknown_sends;
    return response;
}

ExternalFactRequest request_for(const fake::FakeExternalSource& value) {
    ExternalFactRequest request;
    request.identity = value.identity();
    request.query = QueryId{1, 1};
    request.kinds = {QueryEvidenceKind::Orders, QueryEvidenceKind::Trades,
                     QueryEvidenceKind::Positions, QueryEvidenceKind::Funds};
    request.expected_account = value.config().account;
    request.expected_day = value.config().day;
    request.contracts = {value.config().contract};
    request.observation_version = value.config().observation_version;
    request.max_items = 256;
    return request;
}

ExternalFactReadResult read_source(const fake::FakeExternalSource& value,
                                   ExternalFactReaderLimits limits = {}) {
    ExternalFactReader reader(
        [value](const ExternalFactRequest&) { return response_from(value.query()); }, limits);
    return reader.read(request_for(value));
}

ExternalFactReadResult read_not_queried(const fake::FakeExternalSource& value) {
    ExternalFactReader reader([value](const ExternalFactRequest&) {
        auto response = response_from(value.query());
        response.query_executed = false;
        return response;
    });
    return reader.read(request_for(value));
}

ExternalFactReadResult read_throwing(const fake::FakeExternalSource& value) {
    ExternalFactReader reader([value](const ExternalFactRequest&) -> ExternalFactResponse {
        (void)value;
        throw std::runtime_error("synthetic query failure");
    });
    return reader.read(request_for(value));
}

ReconciliationInternalSnapshot make_internal(const RecoveryIdentityFact& identity) {
    ReconciliationInternalSnapshot internal;
    internal.available = true;
    internal.replay_status = ReplayStatus::Complete;
    internal.replay_failure = ReplayFailure::None;
    internal.journal = identity.journal;
    internal.run = identity.run;
    internal.marker_run_id = 1;
    internal.instance = identity.instance;
    internal.day = identity.day;
    internal.account = identity.account.account;
    internal.contract = identity.contract;
    internal.config_digest = identity.config.config_crc32;
    internal.recovery_epoch = identity.recovery_epoch.value;
    internal.loss_generation = identity.loss_generation.value;
    internal.latch_version = identity.latch_version.value;
    internal.last_event_seq = 1;
    internal.last_core_sequence = 1;
    internal.last_ingress_sequence = 1;
    internal.canonical_size = 100;
    internal.canonical_crc32 = 0xABCDEF01U;
    internal.decisions_complete = true;
    internal.digest_coverage_complete = true;
    internal.fault.loss_generation = identity.loss_generation.value;
    internal.fault.latch_version = identity.latch_version.value;
    internal.mode = CoreMode::Ready;

    InternalOrderSnapshot order;
    order.id = OrderId{identity.instance, 1};
    order.reservation = ReservationId{identity.instance, 1};
    order.strategy = StrategyId{"fixture.default.strategy"};
    order.intent = OrderIntent{identity.account.account, identity.contract.instrument,
                               identity.day, Side::Buy, Offset::Open, 4000, 1};
    order.booked = 0;
    order.parts = QuantityParts{};
    order.execution = ExecutionState::Working;
    order.cancel = CancelState::None;
    order.consistency = Consistency::InSync;
    internal.orders.push_back(order);

    Trade trade;
    trade.key = TradeKey{identity.account.account, identity.day, identity.contract.exchange,
                         "fake.trade.scope.v1", "trade-1"};
    trade.order = OrderId{identity.instance, 1};
    trade.instrument = identity.contract.instrument;
    trade.side = Side::Buy;
    trade.offset = Offset::Open;
    trade.quantity = 1;
    trade.price = 4000;
    internal.trades.push_back(InternalTradeSnapshot{trade, LedgerDisposition::Normal});

    internal.position.anchor = PositionAnchor{identity.account.account,
                                              identity.contract.instrument, identity.day, 1,
                                              "fixture.day.v1", {1, 0, 0, 0}};
    internal.position.booked = {1, 0, 0, 0};
    internal.position.frozen = {0, 0, 0, 0};

    internal.funds.observation_present = true;
    internal.funds.external_available = 9000;
    internal.funds.position_epoch = 1;
    internal.funds.view = FundsView{1000, 1000, 0, 9000, true, true, true};
    internal.funds.balance = 10000;
    internal.funds.available = 9000;
    internal.funds.margin = 1000;
    internal.funds.frozen = 0;
    internal.funds.currency = "CNY";
    internal.funds.currency_scale = 2;
    internal.funds.funds_version = 1;
    return internal;
}

AuditIncompleteFact make_audit(const RecoveryIdentityFact& identity, bool active) {
    AuditIncompleteFact audit;
    audit.run = identity.run;
    audit.journal = identity.journal;
    audit.account = identity.account;
    audit.day = identity.day;
    audit.contracts = {identity.contract};
    audit.recovery_epoch = identity.recovery_epoch;
    audit.loss_generation = identity.loss_generation;
    audit.latch_version = identity.latch_version;
    if (active) {
        audit.active = true;
        audit.kind = AuditIncompleteKind::ExternalCoverageGap;
        audit.evidence_refs = {"coverage-1"};
        audit.source_session = identity.external_session;
        audit.first_observed_at = 1;
        audit.last_observed_at = 1;
        audit.range_known = false;
        audit.manual_required = true;
    }
    return audit;
}

ReconciliationRequest make_request(const fake::FakeExternalSource& value,
                                   ExternalFactReaderLimits limits = {}) {
    const auto identity = value.identity();
    ReconciliationRequest request;
    request.internal = make_internal(identity);
    request.identity = identity;
    request.external = read_source(value, limits);
    request.coverage_acceptance = ExternalCoverageAcceptance{
        true, "fake declared scope", EvidenceOrigin::LocalFixture, 1};
    request.audit = make_audit(identity, false);
    request.latch_version = identity.latch_version;
    return request;
}

ReconciliationRequest make_request(fake::FakeScenario scenario) {
    return make_request(source(scenario));
}

} // namespace

TEST_CASE(R3B1_reader_distinguishes_query_states) {
    const auto normal = read_source(source());
    CHECK(normal.status == ExternalFactReadStatus::FactsValidated);
    CHECK(normal.query_executed);
    CHECK(normal.query_completed);
    CHECK(!normal.empty_response);
    CHECK(normal.synthetic_source);
    CHECK(normal.all_facts_valid);
    CHECK(!normal.has_conflict);
    for (const auto& coverage : normal.coverages) {
        CHECK(!query_coverage_is_sufficient(assess_query_coverage(coverage)));
    }

    const auto empty = read_source(source(fake::FakeScenario::EmptyResponse));
    CHECK(empty.status == ExternalFactReadStatus::Empty);
    CHECK(empty.query_completed);
    CHECK(empty.empty_response);

    CHECK(read_source(source(fake::FakeScenario::QueryFailure)).status ==
          ExternalFactReadStatus::QueryFailed);
    CHECK(read_source(source(fake::FakeScenario::PartialResponse)).status ==
          ExternalFactReadStatus::Partial);
    CHECK(read_source(source(fake::FakeScenario::CoverageInsufficient)).status ==
          ExternalFactReadStatus::CoverageUnknown);
    CHECK(read_source(source(fake::FakeScenario::StateChangeDuringQuery)).status ==
          ExternalFactReadStatus::CoverageUnknown);
    CHECK(read_source(source(fake::FakeScenario::MissingPages)).status ==
          ExternalFactReadStatus::Partial);
    CHECK(read_not_queried(source()).status == ExternalFactReadStatus::NotQueried);
    CHECK(read_throwing(source()).status == ExternalFactReadStatus::QueryFailed);

    ExternalFactReaderLimits tiny;
    tiny.max_orders = 0;
    CHECK(read_source(source(), tiny).status == ExternalFactReadStatus::ResourceFailure);

    const auto account_mismatch = read_source(source(fake::FakeScenario::AccountMismatch));
    CHECK(account_mismatch.status == ExternalFactReadStatus::Conflict ||
          account_mismatch.status == ExternalFactReadStatus::InvalidEvidence);
    const auto day_mismatch = read_source(source(fake::FakeScenario::DayMismatch));
    CHECK(day_mismatch.status == ExternalFactReadStatus::Conflict ||
          day_mismatch.status == ExternalFactReadStatus::InvalidEvidence);
}

TEST_CASE(R3B1_reader_dedup_aliases_and_observation_order) {
    const auto duplicate = read_source(source(fake::FakeScenario::DuplicateTrade));
    CHECK(duplicate.status == ExternalFactReadStatus::FactsValidated);
    CHECK_EQ(duplicate.duplicate_trade_count, std::size_t{1});
    CHECK_EQ(duplicate.conflicting_trade_count, std::size_t{0});

    const auto conflicting = read_source(source(fake::FakeScenario::ConflictingTrade));
    CHECK(conflicting.status == ExternalFactReadStatus::Conflict);
    CHECK(conflicting.conflicting_trade_count > 0);

    const auto order_conflict = read_source(source(fake::FakeScenario::ObservationOrderConflict));
    CHECK(order_conflict.status == ExternalFactReadStatus::Conflict);

    const auto unknown_order = read_source(source(fake::FakeScenario::UnknownOrder));
    CHECK(unknown_order.status == ExternalFactReadStatus::FactsValidated);

    const auto unknown_send = read_source(source(fake::FakeScenario::UnknownSend));
    CHECK(unknown_send.status == ExternalFactReadStatus::FactsValidated);
    CHECK(unknown_send.has_open_unknown_send);
    CHECK(!unknown_send.unknown_sends.empty());
    CHECK(!unknown_send_retry_permitted(unknown_send.unknown_sends.front()));
}

TEST_CASE(R3B2_normal_fake_reconciles_only_within_declared_scope) {
    const auto request = make_request(source());
    const auto result = reconcile(request);
    CHECK(result.status == ReconciliationStatus::Reconciled);
    CHECK_EQ(result.blocking_issue_count, std::size_t{0});
    CHECK_EQ(result.review_issue_count, std::size_t{0});
    CHECK(result.synthetic_evidence);
    CHECK(!result.production_trust_available);
    CHECK(result.external_coverage_accepted);
    CHECK_EQ(result.domains.size(), std::size_t{10});
    for (const auto& domain : result.domains) {
        CHECK(domain.status == DomainStatus::Consistent);
    }
}

TEST_CASE(R3B2_r2_failed_and_partial_never_reconcile) {
    auto partial = make_request(source());
    partial.internal.replay_status = ReplayStatus::Partial;
    CHECK(reconcile(partial).status == ReconciliationStatus::NeedsReview);

    auto failed = make_request(source());
    failed.internal.replay_status = ReplayStatus::Failed;
    failed.internal.available = false;
    CHECK(reconcile(failed).status == ReconciliationStatus::Failed);

    auto digest_gap = make_request(source());
    digest_gap.internal.digest_coverage_complete = false;
    CHECK(reconcile(digest_gap).status == ReconciliationStatus::NeedsReview);
}

TEST_CASE(R3B2_coverage_states_and_empty_are_not_reconciled) {
    auto no_acceptance = make_request(source());
    no_acceptance.coverage_acceptance.accepted = false;
    CHECK(reconcile(no_acceptance).status == ReconciliationStatus::NeedsReview);

    CHECK(reconcile(make_request(fake::FakeScenario::EmptyResponse)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::QueryFailure)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::PartialResponse)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::CoverageInsufficient)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::StateChangeDuringQuery)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::MissingPages)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::ConflictingTrade)).status ==
          ReconciliationStatus::Failed);
    CHECK(reconcile(make_request(fake::FakeScenario::UnknownOrder)).status ==
          ReconciliationStatus::NeedsReview);
    CHECK(reconcile(make_request(fake::FakeScenario::AccountMismatch)).status !=
          ReconciliationStatus::Reconciled);
    CHECK(reconcile(make_request(fake::FakeScenario::DayMismatch)).status !=
          ReconciliationStatus::Reconciled);
    CHECK(reconcile(make_request(fake::FakeScenario::PositionFundsInconsistent)).status !=
          ReconciliationStatus::Reconciled);
}

TEST_CASE(R3B2_order_unknown_and_alias_conflicts) {
    auto no_external_order = make_request(source());
    no_external_order.external.orders.clear();
    CHECK(reconcile(no_external_order).status == ReconciliationStatus::NeedsReview);

    auto external_only = make_request(source());
    auto extra = external_only.external.orders.front();
    extra.local_order = OrderId{7, 2};
    extra.external_order->order_ref = "ref-2";
    extra.observation_sequence = 2;
    external_only.external.orders.push_back(extra);
    CHECK(reconcile(external_only).status == ReconciliationStatus::NeedsReview);

    auto alias_conflict = make_request(source());
    auto second = alias_conflict.external.orders.front();
    second.external_order->order_ref = "ref-other";
    second.external_order->order_system_id = "sys-other";
    second.observation_sequence = 2;
    alias_conflict.external.orders.push_back(second);
    auto result = reconcile(alias_conflict);
    CHECK(result.status == ReconciliationStatus::Failed ||
          result.status == ReconciliationStatus::NeedsReview);

    auto shared_alias = make_request(source());
    auto same_alias = shared_alias.external.orders.front();
    same_alias.local_order = OrderId{7, 2};
    same_alias.observation_sequence = 2;
    shared_alias.external.orders.push_back(same_alias);
    CHECK(reconcile(shared_alias).status == ReconciliationStatus::Failed);

    auto created_not_sent = make_request(source());
    created_not_sent.internal.orders.front().execution = ExecutionState::Created;
    CHECK(reconcile(created_not_sent).status == ReconciliationStatus::NeedsReview);
}

TEST_CASE(R3B2_trade_duplicate_late_and_conflicting) {
    CHECK(reconcile(make_request(fake::FakeScenario::DuplicateTrade)).status ==
          ReconciliationStatus::Reconciled);

    auto late = make_request(source());
    auto late_trade = late.external.trades.front();
    late_trade.key.trade_id = "trade-late";
    late_trade.local_order = OrderId{7, 1};
    late_trade.observation_sequence = 2;
    late.external.trades.push_back(late_trade);
    CHECK(reconcile(late).status == ReconciliationStatus::NeedsReview);

    auto missing = make_request(source());
    missing.external.trades.clear();
    CHECK(reconcile(missing).status == ReconciliationStatus::NeedsReview);
}

TEST_CASE(R3B2_positions_funds_unknown_send_audit_and_kill) {
    auto position_mismatch = make_request(source());
    position_mismatch.external.positions.front().booked[0] = 2;
    CHECK(reconcile(position_mismatch).status == ReconciliationStatus::NeedsReview);

    auto funds_mismatch = make_request(source());
    funds_mismatch.external.funds.front().available = 8000;
    CHECK(reconcile(funds_mismatch).status == ReconciliationStatus::NeedsReview);

    auto no_internal_funds = make_request(source());
    no_internal_funds.internal.funds.observation_present = false;
    no_internal_funds.internal.funds.view.has_external = false;
    CHECK(reconcile(no_internal_funds).status == ReconciliationStatus::NeedsReview);

    auto insufficient_funds = make_request(source());
    insufficient_funds.internal.funds.view.uncovered = 1;
    CHECK(reconcile(insufficient_funds).status == ReconciliationStatus::NeedsReview);

    auto unknown = make_request(source());
    unknown.unknown_sends = read_source(source(fake::FakeScenario::UnknownSend)).unknown_sends;
    CHECK(reconcile(unknown).status == ReconciliationStatus::NeedsReview);

    auto active_identity = source().identity();
    active_identity.latch_version = GateLatchVersion{1};
    auto active = make_request(source());
    active.identity = active_identity;
    active.internal = make_internal(active_identity);
    active.internal.latch_version = 1;
    active.internal.fault.latch_version = 1;
    active.audit = make_audit(active_identity, true);
    active.latch_version = active_identity.latch_version;
    CHECK(reconcile(active).status == ReconciliationStatus::NeedsReview);

    auto killed = make_request(source());
    killed.kill_active = true;
    CHECK(reconcile(killed).status == ReconciliationStatus::NeedsReview);

    auto latch_mismatch = make_request(source());
    latch_mismatch.latch_version = GateLatchVersion{9};
    CHECK(reconcile(latch_mismatch).status == ReconciliationStatus::Failed);
}

TEST_CASE(R3B2_identity_and_generation_fail_closed) {
    auto wrong_account = make_request(source());
    wrong_account.identity.account.account = "other";
    CHECK(reconcile(wrong_account).status == ReconciliationStatus::Failed);

    auto wrong_day = make_request(source());
    wrong_day.identity.day = TradingDay{20261207};
    CHECK(reconcile(wrong_day).status == ReconciliationStatus::Failed);

    auto wrong_run = make_request(source());
    wrong_run.identity.run = RunId{"2"};
    CHECK(reconcile(wrong_run).status == ReconciliationStatus::Failed);

    auto wrong_config = make_request(source());
    wrong_config.identity.config.config_crc32 ^= 1U;
    CHECK(reconcile(wrong_config).status == ReconciliationStatus::Failed);

    auto trusted = make_request(source());
    trusted.identity.provenance = IdentityProvenance::TrustedProduction;
    CHECK(reconcile(trusted).status == ReconciliationStatus::Failed);

    auto missing = make_request(source());
    missing.identity.account.account.clear();
    CHECK(reconcile(missing).status == ReconciliationStatus::Failed);

    auto generation = make_request(source());
    generation.internal.fault.loss_generation = 3;
    CHECK(reconcile(generation).status == ReconciliationStatus::Failed);
}

TEST_CASE(R3B2_real_r2_snapshot_is_read_only_and_not_auto_promoted) {
    const auto root = std::filesystem::temp_directory_path() /
        ("p03_r3b1b2_" + std::to_string(
             static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())));
    std::filesystem::create_directories(root);
    const auto journal = root / "case.journal";
    JournalCoordinator coordinator(r2b4b::config(), CoordinatorConfig{});
    CHECK(coordinator.initialize(journal) == CoordinatorError::None);
    const std::vector<BusinessEvent> events{r2b4b::reference_mark(4000),
                                                  r2b4b::submit_order_event()};
    const std::vector<LogicalTime> times{1000, 2000};
    for (std::size_t index = 0; index < events.size(); ++index) {
        const auto submitted = coordinator.submit(events[index], times[index]);
        CHECK(submitted.error == CoordinatorError::None);
        CHECK(submitted.step_result.error == Error::None);
        CHECK(submitted.step_result.applied);
    }
    CHECK(coordinator.shutdown().ok);

    ReplayOptions options;
    options.expected_identity = r2b4b::expected_identity();
    options.expected_config = r2b4b::config();
    options.expected_run_id = 1;
    const auto replay = replay_journal_file(journal, options);
    CHECK(replay.status == ReplayStatus::Complete);
    CHECK(replay.state_view != nullptr);

    RecoveryIdentityFact identity;
    identity.provenance = IdentityProvenance::JournalSelfReported;
    identity.journal = r2b4b::expected_identity();
    identity.run = RunId{"1"};
    identity.instance = r2b4b::fixture_instance;
    identity.day = r2b4b::fixture_day();
    identity.contract = InstrumentKey{"SHFE", "rb2701"};
    identity.config = CoreConfigIdentity{"r2b4b.config", business_config_crc32(r2b4b::config()),
                                        "r2b4b"};
    identity.recovery_epoch = RecoveryEpoch{1};
    identity.loss_generation = LossGeneration{};
    identity.latch_version = GateLatchVersion{};
    identity.account = ExternalAccountIdentity{"acct", "LOCAL", "TestBroker"};
    identity.external_session = SourceSessionIdentity{"fake.external", "fake-session-1", 1};

    const auto snapshot = make_internal_snapshot(replay, identity);
    CHECK(snapshot.available);
    CHECK(snapshot.replay_status == ReplayStatus::Complete);
    CHECK(snapshot.orders.size() == 1);
    CHECK(snapshot.recovery_epoch == replay.marker.recovery_epoch);
    CHECK(snapshot.config_digest == replay.marker.config_digest);

    ReconciliationRequest request;
    request.internal = snapshot;
    request.identity = identity;
    request.external = read_source(source());
    request.coverage_acceptance =
        ExternalCoverageAcceptance{true, "fake declared scope", EvidenceOrigin::LocalFixture, 1};
    request.audit = make_audit(identity, false);
    request.latch_version = identity.latch_version;
    const auto result = reconcile(request);
    CHECK(result.status != ReconciliationStatus::Reconciled);
    CHECK(!result.production_trust_available);

    std::filesystem::remove_all(root);
}





