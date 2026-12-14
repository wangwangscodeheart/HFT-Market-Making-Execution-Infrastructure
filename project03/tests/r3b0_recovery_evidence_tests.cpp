#include "test.hpp"
#include "r3b0_fake_external_source.hpp"
#include "p03/r3b0_recovery_evidence.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace p03;
using namespace p03::r3b0;

namespace {

RecoveryIdentityFact identity() {
    return fake::FakeExternalSource{}.identity();
}

RecoveryIdentityFact expected_identity() {
    auto value = identity();
    value.provenance = IdentityProvenance::HarnessExpected;
    return value;
}

QueryCoverageObservation coverage(QueryEvidenceKind kind = QueryEvidenceKind::Orders) {
    const auto response = fake::FakeExternalSource{}.query();
    const auto index = static_cast<std::size_t>(kind);
    return response.coverages.at(index);
}

OrderObservationFact order() {
    return fake::FakeExternalSource{}.query().orders.at(0);
}

TradeObservationFact trade() {
    return fake::FakeExternalSource{}.query().trades.at(0);
}

PositionObservationFact position() {
    return fake::FakeExternalSource{}.query().positions.at(0);
}

FundsObservationFact funds() {
    return fake::FakeExternalSource{}.query().funds.at(0);
}

UnknownSendFact unknown_send() {
    return fake::FakeExternalSource{{}, fake::FakeScenario::UnknownSend}.query().unknown_sends.at(0);
}

AuditIncompleteFact active_audit() {
    const auto id = identity();
    AuditIncompleteFact value;
    value.active = true;
    value.kind = AuditIncompleteKind::CallbackLoss;
    value.run = id.run;
    value.journal = id.journal;
    value.account = id.account;
    value.day = id.day;
    value.contracts = {id.contract};
    value.first_missing_ingress_sequence = 10;
    value.last_missing_ingress_sequence = 12;
    value.missing_count = 3;
    value.source_session = id.external_session;
    value.recovery_epoch = id.recovery_epoch;
    value.loss_generation = LossGeneration{2};
    value.latch_version = GateLatchVersion{2};
    value.first_observed_at = 20;
    value.last_observed_at = 20;
    value.range_known = true;
    value.related_unknown_send_ids = {"us-1"};
    value.evidence_refs = {"cov-1"};
    value.manual_required = true;
    return value;
}

CertificateEvidenceSet candidate_evidence() {
    const auto source = fake::FakeExternalSource{};
    const auto response = source.query();
    const auto id = source.identity();
    CertificateEvidenceSet evidence;
    evidence.candidate_id = "candidate-1";
    evidence.candidate_version = "1";
    evidence.identity = id;
    evidence.replay.journal = id.journal;
    evidence.replay.status = ReplayStatus::Complete;
    evidence.replay.failure = ReplayFailure::None;
    evidence.replay.last_verified_event_seq = 3;
    evidence.replay.last_applied_event_seq = 3;
    evidence.replay.decisions_complete = true;
    evidence.replay.digest_coverage_complete = true;
    evidence.coverage = response.coverages;
    evidence.orders = response.orders;
    evidence.trades = response.trades;
    evidence.positions = response.positions;
    evidence.funds = response.funds;
    evidence.audit = AuditIncompleteFact{};
    evidence.audit.run = id.run;
    evidence.audit.journal = id.journal;
    evidence.audit.account = id.account;
    evidence.audit.day = id.day;
    evidence.audit.contracts = {id.contract};
    evidence.audit.recovery_epoch = id.recovery_epoch;
    evidence.audit.loss_generation = id.loss_generation;
    evidence.audit.latch_version = id.latch_version;
    evidence.profile_version = source.config().profile;
    evidence.raw_evidence_refs = {"fake://evidence"};
    return evidence;
}

} // namespace

TEST_CASE(R3B0_identity_shape_expected_and_epoch_progress) {
    const auto observed = identity();
    CHECK(validate_recovery_identity(observed) == EvidenceError::None);
    CHECK(!production_identity_trust_available());

    const auto expected = expected_identity();
    CHECK(validate_identity_against_expected(observed, expected) == EvidenceError::None);

    auto wrong_day = observed;
    wrong_day.day = TradingDay{20261207};
    CHECK(validate_identity_against_expected(wrong_day, expected) == EvidenceError::CrossDayMix);

    auto older = observed;
    older.recovery_epoch = RecoveryEpoch{0};
    CHECK(validate_recovery_identity(older) == EvidenceError::MissingRequired);
    older.recovery_epoch = RecoveryEpoch{1};
    auto expected_newer = expected;
    expected_newer.recovery_epoch = RecoveryEpoch{2};
    CHECK(validate_identity_against_expected(older, expected_newer) == EvidenceError::EpochRegression);

    auto progress = observed;
    progress.recovery_epoch = RecoveryEpoch{2};
    progress.loss_generation = LossGeneration{1};
    progress.latch_version = GateLatchVersion{2};
    CHECK(validate_identity_progress(observed, progress) == EvidenceError::None);

    auto regression = observed;
    regression.loss_generation = LossGeneration{1};
    regression.latch_version = GateLatchVersion{1};
    CHECK(validate_identity_progress(progress, regression) == EvidenceError::EpochRegression);

    auto trusted = observed;
    trusted.provenance = IdentityProvenance::TrustedProduction;
    CHECK(validate_recovery_identity(trusted) == EvidenceError::UntrustedSource);

    auto missing = observed;
    missing.run = RunId{};
    CHECK(validate_recovery_identity(missing) == EvidenceError::MissingRequired);
}

TEST_CASE(R3B0_query_coverage_shape_end_and_unknown) {
    const auto normal = coverage();
    CHECK(validate_query_coverage(normal) == EvidenceError::None);
    CHECK(assess_query_coverage(normal) == QueryCoverageAssessment::QueryCompleted);
    CHECK(!query_coverage_is_sufficient(QueryCoverageAssessment::QueryCompleted));

    const auto empty = fake::FakeExternalSource{{}, fake::FakeScenario::EmptyResponse}.query().coverages[0];
    CHECK(validate_query_coverage(empty) == EvidenceError::None);
    CHECK(assess_query_coverage(empty) == QueryCoverageAssessment::QueryCompleted);

    const auto failed = fake::FakeExternalSource{{}, fake::FakeScenario::QueryFailure}.query().coverages[0];
    CHECK(validate_query_coverage(failed) == EvidenceError::None);
    CHECK(assess_query_coverage(failed) == QueryCoverageAssessment::QueryFailed);

    const auto partial = fake::FakeExternalSource{{}, fake::FakeScenario::PartialResponse}.query().coverages[0];
    CHECK(assess_query_coverage(partial) == QueryCoverageAssessment::Incomplete);

    const auto missing_pages = fake::FakeExternalSource{{}, fake::FakeScenario::MissingPages}.query().coverages[0];
    CHECK(assess_query_coverage(missing_pages) == QueryCoverageAssessment::Incomplete);

    const auto unknown = fake::FakeExternalSource{{}, fake::FakeScenario::CoverageInsufficient}.query().coverages[0];
    CHECK(assess_query_coverage(unknown) == QueryCoverageAssessment::CoverageUnknown);

    const auto state_change = fake::FakeExternalSource{{}, fake::FakeScenario::StateChangeDuringQuery}.query().coverages[0];
    CHECK(assess_query_coverage(state_change) == QueryCoverageAssessment::CoverageUnknown);

    auto bad_source = normal;
    bad_source.metadata.source = "other.source";
    CHECK(validate_query_coverage(bad_source) == EvidenceError::WrongIdentity);

    auto bad_absence = normal;
    bad_absence.absence_semantics_proven = true;
    CHECK(validate_query_coverage(bad_absence) == EvidenceError::NotAuthorized);

    auto bad_shape = normal;
    bad_shape.fact.expected_pages = 2;
    bad_shape.fact.received_pages = 3;
    CHECK(validate_query_coverage(bad_shape) == EvidenceError::InvalidInput);
}

TEST_CASE(R3B0_query_boundary_relation_and_scope) {
    const auto left = coverage(QueryEvidenceKind::Orders);
    const auto right = coverage(QueryEvidenceKind::Trades);
    CHECK(compare_coverage_boundaries(left, right) == CoverageBoundaryRelation::WrongScope);
    CHECK(compare_coverage_boundaries(left, left) == CoverageBoundaryRelation::CompatibleIdentityOnly);

    auto wrong_day = left;
    wrong_day.fact.scope.first_day = TradingDay{20261207};
    wrong_day.fact.scope.last_day = TradingDay{20261207};
    CHECK(compare_coverage_boundaries(left, wrong_day) == CoverageBoundaryRelation::WrongTradingDay);

    auto wrong_session = left;
    wrong_session.fact.identity.source_session.session = "other-session";
    CHECK(compare_coverage_boundaries(left, wrong_session) == CoverageBoundaryRelation::WrongIdentity);

    const auto response = fake::FakeExternalSource{}.query();
    const auto& order_fact = response.orders.at(0);
    CHECK(validate_observation_scope_against_coverage(order_fact.account, order_fact.day,
                                                      response.coverages[0].fact.scope.instruments[0],
                                                      response.coverages[0]) == EvidenceError::None);

    auto mismatch = fake::FakeExternalSource{{}, fake::FakeScenario::AccountMismatch}.query();
    CHECK(validate_observation_scope_against_coverage(
              mismatch.orders[0].account, mismatch.orders[0].day,
              mismatch.coverages[0].fact.scope.instruments[0], mismatch.coverages[0]) ==
          EvidenceError::WrongIdentity);

    auto day_mismatch = fake::FakeExternalSource{{}, fake::FakeScenario::DayMismatch}.query();
    CHECK(validate_observation_scope_against_coverage(
              day_mismatch.orders[0].account, day_mismatch.orders[0].day,
              day_mismatch.coverages[0].fact.scope.instruments[0], day_mismatch.coverages[0]) ==
          EvidenceError::WrongTradingDay);

    CHECK(validate_observation_sequence({}) == EvidenceError::NotQueried);
    CHECK(validate_observation_sequence({1, 2, 3}) == EvidenceError::None);
    CHECK(validate_observation_sequence({2, 1}) == EvidenceError::OutOfOrder);
    CHECK(validate_observation_sequence({1, 1}) == EvidenceError::Duplicate);
}

TEST_CASE(R3B0_order_observation_no_auto_alias) {
    const auto valid = order();
    CHECK(validate_order_observation(valid) == EvidenceError::None);
    CHECK(classify_order_observation(valid) == OrderIdentityKind::Complete);

    auto request_only = valid;
    request_only.external_order->order_system_id.clear();
    CHECK(validate_order_observation(request_only) == EvidenceError::None);
    CHECK(classify_order_observation(request_only) == OrderIdentityKind::RequestOnly);

    auto local_only = valid;
    local_only.external_order.reset();
    CHECK(validate_order_observation(local_only) == EvidenceError::None);
    CHECK(classify_order_observation(local_only) == OrderIdentityKind::LocalOnly);

    auto unknown = fake::FakeExternalSource{{}, fake::FakeScenario::UnknownOrder}.query().orders.at(1);
    CHECK(!unknown.local_order.has_value());
    CHECK(validate_order_observation(unknown) == EvidenceError::None);
    CHECK(classify_order_observation(unknown) != OrderIdentityKind::Invalid);

    auto negative = valid;
    negative.cumulative_filled = -1;
    CHECK(validate_order_observation(negative) == EvidenceError::OutOfRange);

    auto overflow = valid;
    overflow.original_quantity = 1;
    overflow.cumulative_filled = 1;
    overflow.remaining = 1;
    CHECK(validate_order_observation(overflow) == EvidenceError::Conflict);

    auto invalid_enum = valid;
    invalid_enum.status = static_cast<ExternalOrderStatus>(99);
    CHECK(validate_order_observation(invalid_enum) == EvidenceError::InvalidInput);
    invalid_enum = valid;
    invalid_enum.cancel_state = static_cast<CancelState>(99);
    CHECK(validate_order_observation(invalid_enum) == EvidenceError::InvalidInput);

    auto bad_id = valid;
    bad_id.local_order = OrderId{0, 0};
    CHECK(validate_order_observation(bad_id) == EvidenceError::InvalidInput);

    auto mismatch = fake::FakeExternalSource{{}, fake::FakeScenario::AccountMismatch}.query().orders.at(0);
    CHECK(validate_order_observation(mismatch) == EvidenceError::WrongIdentity);

    ExternalOrderIdentity left;
    left.exchange = "SHFE";
    left.order_system_id = "sys-1";
    left.front_id = 1;
    left.session_id = 1;
    left.order_ref = "ref-1";
    auto right = left;
    SourceSessionIdentity left_session{"fake.external", "session-1", 1};
    SourceSessionIdentity right_session{"fake.external", "session-2", 1};
    CHECK(compare_external_aliases(left, left_session, right, right_session) ==
          ExternalAliasMatch::Mismatch);
    right.order_system_id.clear();
    CHECK(compare_external_aliases(left, left_session, right, right_session) ==
          ExternalAliasMatch::InsufficientIdentity);
}

TEST_CASE(R3B0_trade_observation_dedup) {
    const auto valid = trade();
    CHECK(validate_trade_observation(valid) == EvidenceError::None);
    CHECK(compare_trade_observations(valid, valid) == TradeObservationRelation::Identical);

    auto other_source = valid;
    other_source.source_session.session = "other-session";
    CHECK(compare_trade_observations(valid, other_source) == TradeObservationRelation::Identical);

    auto distinct = valid;
    distinct.key.trade_id = "trade-2";
    CHECK(compare_trade_observations(valid, distinct) == TradeObservationRelation::Distinct);

    const auto duplicate = fake::FakeExternalSource{{}, fake::FakeScenario::DuplicateTrade}.query().trades;
    CHECK(compare_trade_observations(duplicate[0], duplicate[1]) == TradeObservationRelation::Identical);

    const auto conflicting = fake::FakeExternalSource{{}, fake::FakeScenario::ConflictingTrade}.query().trades;
    CHECK(compare_trade_observations(conflicting[0], conflicting[1]) == TradeObservationRelation::Conflicting);

    auto negative = valid;
    negative.quantity = -1;
    CHECK(validate_trade_observation(negative) == EvidenceError::OutOfRange);

    auto invalid_side = valid;
    invalid_side.side = static_cast<Side>(99);
    CHECK(validate_trade_observation(invalid_side) == EvidenceError::InvalidInput);

    auto invalid_offset = valid;
    invalid_offset.offset = static_cast<Offset>(99);
    CHECK(validate_trade_observation(invalid_offset) == EvidenceError::InvalidInput);

    auto missing_id = valid;
    missing_id.key.trade_id.clear();
    CHECK(validate_trade_observation(missing_id) == EvidenceError::MissingRequired);
}

TEST_CASE(R3B0_position_funds_presence_scope_and_inconsistency) {
    const auto valid_position = position();
    const auto valid_funds = funds();
    CHECK(validate_position_observation(valid_position) == EvidenceError::None);
    CHECK(validate_funds_observation(valid_funds) == EvidenceError::None);
    CHECK(validate_position_funds_scope(valid_position, valid_funds, "acct", TradingDay{20261206}) ==
          EvidenceError::None);

    auto not_queried = valid_position;
    not_queried.presence = ObservationPresence::NotQueried;
    not_queried.booked = {};
    not_queried.frozen = {};
    not_queried.in_transit = {};
    CHECK(validate_position_observation(not_queried) == EvidenceError::None);

    auto failed = valid_position;
    failed.presence = ObservationPresence::QueryFailed;
    failed.query_error = Error::InjectedFailure;
    failed.booked = {};
    failed.frozen = {};
    failed.in_transit = {};
    CHECK(validate_position_observation(failed) == EvidenceError::None);

    auto failed_without_error = failed;
    failed_without_error.query_error = Error::None;
    CHECK(validate_position_observation(failed_without_error) == EvidenceError::MissingRequired);

    auto negative = valid_position;
    negative.booked[0] = -1;
    CHECK(validate_position_observation(negative) == EvidenceError::OutOfRange);

    auto invalid_presence = valid_position;
    invalid_presence.presence = static_cast<ObservationPresence>(99);
    CHECK(validate_position_observation(invalid_presence) == EvidenceError::InvalidInput);

    auto funds_overflow = valid_funds;
    funds_overflow.balance = max_money;
    funds_overflow.available = max_money;
    funds_overflow.margin = max_money;
    funds_overflow.frozen = max_money;
    CHECK(validate_funds_observation(funds_overflow) == EvidenceError::NeedsReview ||
          validate_funds_observation(funds_overflow) == EvidenceError::Overflow);

    const auto inconsistent = fake::FakeExternalSource{{}, fake::FakeScenario::PositionFundsInconsistent}
        .query();
    CHECK(validate_funds_observation(inconsistent.funds.at(0)) == EvidenceError::NeedsReview);
    CHECK(validate_position_funds_scope(inconsistent.positions.at(0), inconsistent.funds.at(0),
                                        "acct", TradingDay{20261206}) == EvidenceError::NeedsReview);

    const auto day_mismatch = fake::FakeExternalSource{{}, fake::FakeScenario::DayMismatch}.query();
    CHECK(validate_position_funds_scope(day_mismatch.positions.at(0), day_mismatch.funds.at(0),
                                        "acct", TradingDay{20261206}) == EvidenceError::WrongTradingDay);

    auto funds_failed = valid_funds;
    funds_failed.presence = ObservationPresence::QueryFailed;
    funds_failed.query_error = Error::InjectedFailure;
    funds_failed.balance = 0;
    funds_failed.available = 0;
    funds_failed.margin = 0;
    funds_failed.frozen = 0;
    CHECK(validate_funds_observation(funds_failed) == EvidenceError::None);
    CHECK(validate_position_funds_scope(valid_position, funds_failed, "acct", TradingDay{20261206}) ==
          EvidenceError::QueryFailed);
}

TEST_CASE(R3B0_unknown_send_never_retries) {
    const auto valid = unknown_send();
    CHECK(validate_unknown_send(valid) == EvidenceError::None);
    CHECK(!unknown_send_retry_permitted(valid));
    CHECK(valid.state == UnknownSendState::Open);
    CHECK(valid.manual_review_required);

    auto no_manual = valid;
    no_manual.manual_review_required = false;
    CHECK(validate_unknown_send(no_manual) == EvidenceError::NeedsReview);

    auto present = valid;
    present.state = UnknownSendState::ResolvedPresent;
    present.external_exists = true;
    present.external_order = order().external_order;
    CHECK(validate_unknown_send(present) == EvidenceError::NeedsReview);

    auto absent = valid;
    absent.state = UnknownSendState::ResolvedAbsent;
    absent.external_exists = false;
    absent.manual_review_required = false;
    CHECK(validate_unknown_send(absent) == EvidenceError::NeedsReview);
    CHECK(!unknown_send_retry_permitted(absent));

    absent.coverage.reset();
    CHECK(validate_unknown_send(absent) == EvidenceError::NeedsReview);

    auto wrong_confirmation = valid;
    wrong_confirmation.state = UnknownSendState::ResolvedAbsent;
    wrong_confirmation.external_exists = true;
    CHECK(validate_unknown_send(wrong_confirmation) == EvidenceError::Conflict);
}

TEST_CASE(R3B0_audit_incomplete_monotonic_and_resolution) {
    const auto active = active_audit();
    CHECK(validate_audit_incomplete(active) == EvidenceError::None);
    CHECK(validate_audit_loss_relationship(active) == EvidenceError::None);

    auto no_loss = active;
    no_loss.loss_generation = LossGeneration{};
    CHECK(validate_audit_loss_relationship(no_loss) == EvidenceError::MissingRequired);

    auto next = active;
    next.active = false;
    next.resolved = true;
    next.resolved_through = 10;
    next.evidence_refs = {"cov-1"};
    AuditResolutionEvidence resolution;
    resolution.coverage_refs = {"cov-1"};
    resolution.certificate_candidate_refs = {"candidate-1"};
    resolution.resolved_through = 10;
    CHECK(validate_audit_transition(active, next, resolution) == EvidenceError::None);

    AuditResolutionEvidence empty_resolution;
    CHECK(validate_audit_transition(active, next, empty_resolution) == EvidenceError::MissingRequired);

    auto regression = active;
    regression.loss_generation = LossGeneration{1};
    regression.latch_version = GateLatchVersion{2};
    CHECK(validate_audit_transition(active, regression, resolution) == EvidenceError::EpochRegression);

    auto unresolved_loss = active;
    unresolved_loss.active = false;
    unresolved_loss.resolved = false;
    CHECK(validate_audit_loss_relationship(unresolved_loss) == EvidenceError::NeedsReview);
}

TEST_CASE(R3B0_certificate_candidate_is_never_issuable) {
    const auto evidence = candidate_evidence();
    const auto candidate = evaluate_certificate_candidate(evidence);
    CHECK(candidate.status == CertificateCandidateStatus::NotIssuable);
    CHECK(!certificate_candidate_issuable(candidate.status));
    CHECK(!candidate.issues.empty());

    auto incomplete = evidence;
    incomplete.coverage.clear();
    const auto incomplete_candidate = evaluate_certificate_candidate(incomplete);
    CHECK(incomplete_candidate.status != CertificateCandidateStatus::NotIssuable);
    CHECK(!certificate_candidate_issuable(incomplete_candidate.status));

    auto unknown = evidence;
    unknown.unknown_sends = {unknown_send()};
    const auto unknown_candidate = evaluate_certificate_candidate(unknown);
    CHECK(unknown_candidate.status == CertificateCandidateStatus::NeedsReview);
    CHECK(!certificate_candidate_issuable(unknown_candidate.status));

    auto active = evidence;
    active.audit = active_audit();
    active.identity.loss_generation = active.audit.loss_generation;
    active.identity.latch_version = active.audit.latch_version;
    const auto active_candidate = evaluate_certificate_candidate(active);
    CHECK(active_candidate.status == CertificateCandidateStatus::NeedsReview);
    CHECK(!certificate_candidate_issuable(active_candidate.status));

    auto wrong_replay = evidence;
    wrong_replay.replay.journal = JournalIdentity{JournalId{"other.journal"}, WriterEpoch{1}};
    const auto wrong_candidate = evaluate_certificate_candidate(wrong_replay);
    CHECK(wrong_candidate.status == CertificateCandidateStatus::NeedsReview);
    CHECK(!certificate_candidate_issuable(wrong_candidate.status));

    auto oversized = evidence;
    oversized.coverage.resize(max_container_items + 1);
    const auto oversized_candidate = evaluate_certificate_candidate(oversized);
    CHECK(oversized_candidate.status == CertificateCandidateStatus::Failed);
    CHECK(!certificate_candidate_issuable(oversized_candidate.status));
}

TEST_CASE(R3B0_fake_source_all_scenarios_and_no_capabilities) {
    const std::array<fake::FakeScenario, 15> scenarios = {
        fake::FakeScenario::NormalComplete,
        fake::FakeScenario::EmptyResponse,
        fake::FakeScenario::QueryFailure,
        fake::FakeScenario::PartialResponse,
        fake::FakeScenario::StateChangeDuringQuery,
        fake::FakeScenario::DuplicateTrade,
        fake::FakeScenario::ConflictingTrade,
        fake::FakeScenario::UnknownOrder,
        fake::FakeScenario::UnknownSend,
        fake::FakeScenario::AccountMismatch,
        fake::FakeScenario::DayMismatch,
        fake::FakeScenario::CoverageInsufficient,
        fake::FakeScenario::MissingPages,
        fake::FakeScenario::ObservationOrderConflict,
        fake::FakeScenario::PositionFundsInconsistent,
    };
    for (const auto scenario : scenarios) {
        const fake::FakeExternalSource source({}, scenario);
        const auto first = source.query();
        const auto second = source.query();
        CHECK(first.scenario == scenario);
        CHECK(first.synthetic_only);
        CHECK(!first.external_network_used);
        CHECK(!first.ctp_used);
        CHECK(!first.can_send_order);
        CHECK(!first.can_cancel_order);
        CHECK_EQ(first.coverages.size(), std::size_t{4});
        CHECK_EQ(first.coverages.size(), second.coverages.size());
        CHECK_EQ(first.orders.size(), second.orders.size());
        CHECK_EQ(first.trades.size(), second.trades.size());
        CHECK_EQ(first.positions.size(), second.positions.size());
        CHECK_EQ(first.funds.size(), second.funds.size());
        CHECK_EQ(first.unknown_sends.size(), second.unknown_sends.size());
        for (const auto& item : first.coverages) {
            CHECK(validate_query_coverage(item) == EvidenceError::None);
            CHECK(!query_coverage_is_sufficient(assess_query_coverage(item)));
        }
        for (const auto& item : first.orders) {
            CHECK(validate_order_observation(item) == EvidenceError::None ||
                  scenario == fake::FakeScenario::AccountMismatch);
        }
    }

    const auto normal = fake::FakeExternalSource{}.query();
    CHECK(validate_order_observation(normal.orders.at(0)) == EvidenceError::None);
    CHECK(validate_trade_observation(normal.trades.at(0)) == EvidenceError::None);
    CHECK(validate_position_observation(normal.positions.at(0)) == EvidenceError::None);
    CHECK(validate_funds_observation(normal.funds.at(0)) == EvidenceError::None);

    const auto empty = fake::FakeExternalSource{{}, fake::FakeScenario::EmptyResponse}.query();
    CHECK(empty.orders.empty());
    CHECK(empty.trades.empty());
    CHECK(empty.positions.empty());
    CHECK(empty.funds.empty());

    const auto unknown_order = fake::FakeExternalSource{{}, fake::FakeScenario::UnknownOrder}.query();
    CHECK(!unknown_order.orders.at(1).local_order.has_value());
    CHECK(classify_order_observation(unknown_order.orders.at(1)) != OrderIdentityKind::Invalid);

    const auto unknown_send_response = fake::FakeExternalSource{{}, fake::FakeScenario::UnknownSend}.query();
    CHECK_EQ(unknown_send_response.unknown_sends.size(), std::size_t{1});
    CHECK(!unknown_send_retry_permitted(unknown_send_response.unknown_sends.at(0)));

    const auto order_conflict = fake::FakeExternalSource{{}, fake::FakeScenario::ObservationOrderConflict}.query();
    CHECK_EQ(order_conflict.orders.size(), std::size_t{2});
    CHECK(validate_observation_sequence({order_conflict.orders[0].observation_sequence,
                                         order_conflict.orders[1].observation_sequence}) ==
          EvidenceError::OutOfOrder);

    const auto inconsistent = fake::FakeExternalSource{{}, fake::FakeScenario::PositionFundsInconsistent}.query();
    CHECK(validate_funds_observation(inconsistent.funds.at(0)) == EvidenceError::NeedsReview);
}

TEST_CASE(R3B0_validation_is_pure_and_bounded) {
    auto original = order();
    const auto copy = original;
    (void)validate_order_observation(original);
    CHECK(original.local_order == copy.local_order);
    CHECK(original.account == copy.account);
    CHECK(original.instrument == copy.instrument);
    CHECK(original.day == copy.day);
    CHECK(original.cumulative_filled == copy.cumulative_filled);
    CHECK(original.remaining == copy.remaining);
    CHECK(original.observation_sequence == copy.observation_sequence);

    auto bad = coverage();
    bad.metadata.source = std::string(129, 'x');
    CHECK(validate_query_coverage(bad) == EvidenceError::InvalidInput);

    QueryCoverageScope too_many;
    too_many.contracts = ContractCoverage::ExplicitContracts;
    for (int index = 0; index < 257; ++index) {
        too_many.instruments.push_back(InstrumentKey{"SHFE", "rb" + std::to_string(index)});
    }
    too_many.first_day = TradingDay{20261206};
    too_many.last_day = TradingDay{20261206};
    too_many.kind = QueryEvidenceKind::Orders;
    too_many.orders = OrderCoverage::ActiveOnly;
    CHECK(too_many.validate_shape() == Error::InvalidInput);

    CHECK(!certificate_candidate_issuable(CertificateCandidateStatus::NotIssuable));
    CHECK(!certificate_candidate_issuable(CertificateCandidateStatus::Incomplete));
    CHECK(!certificate_candidate_issuable(CertificateCandidateStatus::NeedsReview));
    CHECK(!certificate_candidate_issuable(CertificateCandidateStatus::Failed));
}

