#include "test.hpp"
#include "r2b4b_common.hpp"
#include "r3b0_fake_external_source.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/core_replay.hpp"
#include "p03/journal_coordinator.hpp"
#include "p03/r3_certificate_candidate.hpp"
#include "p03/r3_external_fact_reader.hpp"
#include "p03/r3_reconciliation_engine.hpp"
#include <chrono>
#include <filesystem>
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
    config.contracts = {config.contract};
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

fake::FakeExternalSource source(fake::FakeConfig config = fake_config(),
                                fake::FakeScenario scenario =
                                    fake::FakeScenario::NormalComplete) {
    return fake::FakeExternalSource(std::move(config), scenario);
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
    request.contracts = value.config().contracts.empty()
        ? std::vector<InstrumentKey>{value.config().contract}
        : value.config().contracts;
    request.observation_version = value.config().observation_version;
    request.max_items = 256;
    return request;
}

ExternalFactReadResult read_source(const fake::FakeExternalSource& value) {
    ExternalFactReader reader(
        [value](const ExternalFactRequest&) { return response_from(value.query()); });
    return reader.read(request_for(value));
}

ReconciliationInternalSnapshot make_internal(
    const RecoveryIdentityFact& identity, const std::vector<InstrumentKey>& contracts) {
    ReconciliationInternalSnapshot internal;
    const auto all_contracts = contracts.empty()
        ? std::vector<InstrumentKey>{identity.contract}
        : contracts;
    internal.available = true;
    internal.replay_status = ReplayStatus::Complete;
    internal.replay_failure = ReplayFailure::None;
    internal.journal = identity.journal;
    internal.run = identity.run;
    internal.marker_run_id = 1;
    internal.instance = identity.instance;
    internal.day = identity.day;
    internal.account = identity.account.account;
    internal.contract = all_contracts.front();
    internal.contracts = all_contracts;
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

    for (const auto& contract : all_contracts) {
        InternalPositionSnapshot position;
        position.anchor = PositionAnchor{identity.account.account, contract.instrument,
                                         identity.day, 1, "fixture.day.v1", {1, 0, 0, 0}};
        position.contract = contract;
        position.booked = {1, 0, 0, 0};
        position.frozen = {0, 0, 0, 0};
        internal.positions.push_back(position);
        if (internal.positions.size() == 1) internal.position = position;
    }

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

ReconciliationRequest make_reconciliation_request(const fake::FakeExternalSource& value) {
    const auto identity = value.identity();
    const auto contracts = value.config().contracts.empty()
        ? std::vector<InstrumentKey>{value.config().contract}
        : value.config().contracts;
    ReconciliationRequest request;
    request.internal = make_internal(identity, contracts);
    request.identity = identity;
    request.external = read_source(value);
    request.coverage_acceptance = ExternalCoverageAcceptance{
        true, "fake declared scope", EvidenceOrigin::LocalFixture, 1};
    request.audit = make_audit(identity, false);
    request.latch_version = identity.latch_version;
    return request;
}

CertificateCandidateEvaluationRequest make_eval_request(
    const fake::FakeExternalSource& value) {
    CertificateCandidateEvaluationRequest request;
    request.candidate_id = "candidate-1";
    request.candidate_version = "1";
    request.reconciliation = make_reconciliation_request(value);
    request.reconciliation_result = reconcile(request.reconciliation);
    request.provenance = CertificateEvidenceProvenance::SyntheticFake;
    request.synthetic_evidence = true;
    request.candidate_fence = make_evidence_fence(request.reconciliation);
    request.current_fence = request.candidate_fence;
    request.current_time = 1;
    request.coverage_consistency = assess_coverage_consistency(
        query_frames_from_read(request.reconciliation.external),
        fake_read_only_capabilities());
    return request;
}

CertificateCandidateEvaluation evaluate_request(
    const CertificateCandidateEvaluationRequest& request) {
    return evaluate_certificate_candidate_evidence(request);
}

bool has_reason(const CertificateCandidateEvaluation& evaluation, CertificateReason reason) {
    return certificate_evaluation_has_reason(evaluation, reason);
}

} // namespace

TEST_CASE(R3B3_funds_full_fields_and_versions) {
    const auto normal = make_eval_request(source());
    CHECK(normal.reconciliation_result.status == ReconciliationStatus::Reconciled);
    const auto normal_eval = evaluate_request(normal);
    CHECK(normal_eval.status == CertificateCandidateStatus::NotIssuable);
    CHECK(normal_eval.candidate_structurally_valid);
    CHECK(normal_eval.synthetic_evidence);
    CHECK(!normal_eval.production_trust_available);
    CHECK(normal_eval.fence_matches);
    CHECK(has_reason(normal_eval, CertificateReason::SyntheticEvidence));
    CHECK(has_reason(normal_eval, CertificateReason::ProductionTrustUnavailable));
    CHECK(!certificate_evaluation_issuable(normal_eval));

    auto available_conflict = make_eval_request(source());
    available_conflict.reconciliation.external.funds.front().available = 8000;
    available_conflict.reconciliation_result = reconcile(available_conflict.reconciliation);
    const auto available_eval = evaluate_request(available_conflict);
    CHECK(available_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(available_eval, CertificateReason::FundsIncomplete));

    auto missing_balance = make_eval_request(
        source(fake_config(), fake::FakeScenario::FundsMissingBalance));
    const auto missing_balance_eval = evaluate_request(missing_balance);
    CHECK(missing_balance_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(missing_balance_eval, CertificateReason::FundsIncomplete));

    auto missing_margin = make_eval_request(
        source(fake_config(), fake::FakeScenario::FundsMissingMargin));
    CHECK(evaluate_request(missing_margin).status == CertificateCandidateStatus::NeedsReview);

    auto missing_frozen = make_eval_request(
        source(fake_config(), fake::FakeScenario::FundsMissingFrozen));
    CHECK(evaluate_request(missing_frozen).status == CertificateCandidateStatus::NeedsReview);

    auto version_conflict = make_eval_request(source());
    version_conflict.reconciliation.external.funds.front().observation_version = 2;
    version_conflict.reconciliation_result = reconcile(version_conflict.reconciliation);
    const auto version_eval = evaluate_request(version_conflict);
    CHECK(version_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(version_eval, CertificateReason::FundsIncomplete));

    auto overflow = make_eval_request(source());
    overflow.reconciliation.external.funds.front().balance = -1;
    const auto overflow_eval = evaluate_request(overflow);
    CHECK(overflow_eval.status == CertificateCandidateStatus::Failed);
    CHECK(has_reason(overflow_eval, CertificateReason::Conflict));

    auto account_mismatch = make_eval_request(
        source(fake_config(), fake::FakeScenario::AccountMismatch));
    const auto account_eval = evaluate_request(account_mismatch);
    CHECK(account_eval.status == CertificateCandidateStatus::Failed);

    auto currency_mismatch = make_eval_request(source());
    currency_mismatch.reconciliation.external.funds.front().currency = "USD";
    currency_mismatch.reconciliation_result = reconcile(currency_mismatch.reconciliation);
    CHECK(evaluate_request(currency_mismatch).status == CertificateCandidateStatus::Failed);

    auto scale_mismatch = make_eval_request(source());
    scale_mismatch.reconciliation.external.funds.front().currency_scale = 3;
    scale_mismatch.reconciliation_result = reconcile(scale_mismatch.reconciliation);
    CHECK(evaluate_request(scale_mismatch).status == CertificateCandidateStatus::Failed);

    auto overflow_funds = source().query().funds.front();
    overflow_funds.balance = max_money;
    overflow_funds.available = max_money;
    overflow_funds.margin = max_money;
    overflow_funds.frozen = max_money;
    CHECK(validate_funds_observation(overflow_funds) == EvidenceError::NeedsReview);
    auto over_max = overflow_funds;
    over_max.balance = max_money + 1;
    CHECK(validate_funds_observation(over_max) == EvidenceError::OutOfRange);
}

TEST_CASE(R3B3_multi_contract_account_level_coverage) {
    auto multi_config = fake_config();
    multi_config.contracts = {InstrumentKey{"SHFE", "rb2701"}, InstrumentKey{"SHFE", "rb2702"}};
    const auto multi = make_eval_request(source(multi_config));
    CHECK(multi.reconciliation_result.status == ReconciliationStatus::Reconciled);
    const auto multi_eval = evaluate_request(multi);
    CHECK(multi_eval.status == CertificateCandidateStatus::NotIssuable);
    CHECK(multi_eval.candidate_structurally_valid);
    CHECK(!multi_eval.production_trust_available);

    auto missing_contract = make_eval_request(source(multi_config));
    missing_contract.reconciliation.external.positions.pop_back();
    missing_contract.reconciliation_result = reconcile(missing_contract.reconciliation);
    const auto missing_eval = evaluate_request(missing_contract);
    CHECK(missing_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(missing_eval, CertificateReason::MultiContractIncomplete));

    auto extra_contract = make_eval_request(source(multi_config));
    auto extra = extra_contract.reconciliation.external.positions.front();
    extra.contract = InstrumentKey{"SHFE", "rb2703"};
    extra_contract.reconciliation.external.positions.push_back(extra);
    extra_contract.reconciliation_result = reconcile(extra_contract.reconciliation);
    const auto extra_eval = evaluate_request(extra_contract);
    CHECK(extra_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(extra_eval, CertificateReason::MultiContractIncomplete));

    auto bucket_conflict = make_eval_request(source(multi_config));
    bucket_conflict.reconciliation.external.positions.front().booked[1] = 1;
    bucket_conflict.reconciliation_result = reconcile(bucket_conflict.reconciliation);
    CHECK(reconcile(bucket_conflict.reconciliation).status == ReconciliationStatus::NeedsReview);

    auto frozen_conflict = make_eval_request(source(multi_config));
    frozen_conflict.reconciliation.external.positions.front().frozen[0] = 1;
    frozen_conflict.reconciliation_result = reconcile(frozen_conflict.reconciliation);
    const auto frozen_eval = evaluate_request(frozen_conflict);
    CHECK(frozen_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(frozen_eval, CertificateReason::MultiContractIncomplete));

    auto in_transit = make_eval_request(source(multi_config));
    in_transit.reconciliation.external.positions.front().in_transit[0] = 1;
    in_transit.reconciliation_result = reconcile(in_transit.reconciliation);
    CHECK(reconcile(in_transit.reconciliation).status == ReconciliationStatus::NeedsReview);

    auto cross_day = make_eval_request(source(multi_config));
    cross_day.reconciliation.external.positions.front().day = TradingDay{20261207};
    cross_day.reconciliation_result = reconcile(cross_day.reconciliation);
    const auto cross_day_eval = evaluate_request(cross_day);
    CHECK(cross_day_eval.status == CertificateCandidateStatus::Failed);

    auto account_mix = make_eval_request(source(multi_config));
    account_mix.reconciliation.external.positions.front().account.account = "other";
    account_mix.reconciliation_result = reconcile(account_mix.reconciliation);
    CHECK(evaluate_request(account_mix).status == CertificateCandidateStatus::Failed);
}

TEST_CASE(R3B3_candidate_synthetic_never_issuable) {
    const auto request = make_eval_request(source());
    const auto evaluation = evaluate_request(request);
    CHECK(evaluation.status == CertificateCandidateStatus::NotIssuable);
    CHECK(evaluation.candidate_structurally_valid);
    CHECK(evaluation.synthetic_evidence);
    CHECK(!evaluation.production_trust_available);
    CHECK(!certificate_evaluation_issuable(evaluation));
    CHECK(has_reason(evaluation, CertificateReason::SyntheticEvidence));
    CHECK(has_reason(evaluation, CertificateReason::ProductionTrustUnavailable));
}

TEST_CASE(R3B3_r2_partial_failed_unknown_audit_kill) {
    auto partial = make_eval_request(source());
    partial.reconciliation.internal.replay_status = ReplayStatus::Partial;
    partial.reconciliation_result = ReconciliationResult{};
    partial.reconciliation_result.status = ReconciliationStatus::NeedsReview;
    const auto partial_eval = evaluate_request(partial);
    CHECK(partial_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(partial_eval, CertificateReason::R2Incomplete));

    auto failed = make_eval_request(source());
    failed.reconciliation.internal.replay_status = ReplayStatus::Failed;
    failed.reconciliation.internal.available = false;
    failed.reconciliation_result = ReconciliationResult{};
    failed.reconciliation_result.status = ReconciliationStatus::Failed;
    const auto failed_eval = evaluate_request(failed);
    CHECK(failed_eval.status == CertificateCandidateStatus::Failed);
    CHECK(has_reason(failed_eval, CertificateReason::R2Failed));

    auto unknown = make_eval_request(source());
    unknown.reconciliation.unknown_sends =
        read_source(source(fake_config(), fake::FakeScenario::UnknownSend)).unknown_sends;
    unknown.reconciliation_result = reconcile(unknown.reconciliation);
    const auto unknown_eval = evaluate_request(unknown);
    CHECK(unknown_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(unknown_eval, CertificateReason::UnknownSend));

    auto audit_identity = source().identity();
    audit_identity.latch_version = GateLatchVersion{1};
    auto audit_request = make_reconciliation_request(source());
    audit_request.identity = audit_identity;
    audit_request.internal = make_internal(audit_identity, {audit_identity.contract});
    audit_request.internal.latch_version = 1;
    audit_request.internal.fault.latch_version = 1;
    audit_request.audit = make_audit(audit_identity, true);
    audit_request.latch_version = audit_identity.latch_version;
    CertificateCandidateEvaluationRequest audit_eval_request;
    audit_eval_request.candidate_id = "candidate-audit";
    audit_eval_request.candidate_version = "1";
    audit_eval_request.reconciliation = audit_request;
    audit_eval_request.reconciliation_result = reconcile(audit_request);
    audit_eval_request.candidate_fence = make_evidence_fence(audit_request);
    audit_eval_request.current_fence = audit_eval_request.candidate_fence;
    audit_eval_request.coverage_consistency = assess_coverage_consistency(
        query_frames_from_read(audit_request.external), fake_read_only_capabilities());
    const auto audit_eval = evaluate_request(audit_eval_request);
    CHECK(audit_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(audit_eval, CertificateReason::AuditIncomplete));

    auto killed = make_eval_request(source());
    killed.reconciliation.kill_active = true;
    killed.reconciliation_result = reconcile(killed.reconciliation);
    const auto killed_eval = evaluate_request(killed);
    CHECK(killed_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(killed_eval, CertificateReason::KillActive));

    auto latch = make_eval_request(source());
    latch.reconciliation.latch_version = GateLatchVersion{9};
    latch.reconciliation_result = reconcile(latch.reconciliation);
    const auto latch_eval = evaluate_request(latch);
    CHECK(latch_eval.status == CertificateCandidateStatus::Failed);
    CHECK(has_reason(latch_eval, CertificateReason::LatchVersionChanged));
}

TEST_CASE(R3B3_coverage_identity_and_generation_fail_closed) {
    const auto query_failed = make_eval_request(
        source(fake_config(), fake::FakeScenario::QueryFailure));
    const auto query_failed_eval = evaluate_request(query_failed);
    CHECK(query_failed_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(query_failed_eval, CertificateReason::QueryCoverageExpired));

    const auto empty = make_eval_request(
        source(fake_config(), fake::FakeScenario::EmptyResponse));
    const auto empty_eval = evaluate_request(empty);
    CHECK(empty_eval.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(empty_eval, CertificateReason::MissingEvidence));

    const auto partial = make_eval_request(
        source(fake_config(), fake::FakeScenario::PartialResponse));
    CHECK(evaluate_request(partial).status == CertificateCandidateStatus::NeedsReview);

    auto wrong_account = make_eval_request(
        source(fake_config(), fake::FakeScenario::AccountMismatch));
    const auto wrong_account_eval = evaluate_request(wrong_account);
    CHECK(wrong_account_eval.status == CertificateCandidateStatus::Failed);

    auto loss = make_eval_request(source());
    loss.reconciliation.identity.loss_generation = LossGeneration{2};
    const auto loss_eval = evaluate_request(loss);
    CHECK(loss_eval.status == CertificateCandidateStatus::Failed);
    CHECK(has_reason(loss_eval, CertificateReason::LossGenerationMismatch));

    auto config_mismatch = make_eval_request(source());
    config_mismatch.reconciliation.identity.config.config_crc32 ^= 1U;
    config_mismatch.reconciliation_result = reconcile(config_mismatch.reconciliation);
    CHECK(evaluate_request(config_mismatch).status == CertificateCandidateStatus::Failed);

    auto trusted = make_eval_request(source());
    trusted.provenance = CertificateEvidenceProvenance::TrustedExternal;
    const auto trusted_eval = evaluate_request(trusted);
    CHECK(trusted_eval.status == CertificateCandidateStatus::NotIssuable);
    CHECK(!trusted_eval.production_trust_available);
    CHECK(has_reason(trusted_eval, CertificateReason::ProductionTrustUnavailable));
}

TEST_CASE(R3B3_evidence_versions_expiry_and_invalidation) {
    const auto base = make_eval_request(source());
    const auto base_eval = evaluate_request(base);
    CHECK(base_eval.status == CertificateCandidateStatus::NotIssuable);
    CHECK(base_eval.candidate_structurally_valid);

    const auto changed = [&](auto mutate) {
        auto request = base;
        mutate(request.current_fence);
        return evaluate_request(request);
    };
    auto event = changed([](CertificateEvidenceFence& fence) { fence.last_event_seq += 1; });
    CHECK(event.status == CertificateCandidateStatus::NeedsReview);
    CHECK(!event.fence_matches);
    CHECK(has_reason(event, CertificateReason::NewEconomicFact));

    auto day = changed([](CertificateEvidenceFence& fence) {
        fence.day = TradingDay{20261207};
    });
    CHECK(day.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(day, CertificateReason::TradingDayChanged));

    auto account = changed([](CertificateEvidenceFence& fence) {
        fence.account.account = "other";
    });
    CHECK(account.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(account, CertificateReason::AccountChanged));

    auto contracts = changed([](CertificateEvidenceFence& fence) {
        fence.contracts.push_back(InstrumentKey{"SHFE", "rb2702"});
    });
    CHECK(contracts.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(contracts, CertificateReason::ContractUniverseChanged));

    auto recovery = changed([](CertificateEvidenceFence& fence) {
        fence.recovery_epoch = RecoveryEpoch{2};
    });
    CHECK(recovery.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(recovery, CertificateReason::RecoveryEpochChanged));

    auto loss = changed([](CertificateEvidenceFence& fence) {
        fence.loss_generation = LossGeneration{1};
    });
    CHECK(loss.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(loss, CertificateReason::LossGenerationChanged));

    auto latch = changed([](CertificateEvidenceFence& fence) {
        fence.latch_version = GateLatchVersion{1};
    });
    CHECK(latch.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(latch, CertificateReason::LatchVersionChanged));

    auto coverage = changed([](CertificateEvidenceFence& fence) {
        fence.coverage_version += 1;
    });
    CHECK(coverage.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(coverage, CertificateReason::QueryCoverageExpired));

    auto journal = changed([](CertificateEvidenceFence& fence) {
        fence.journal = JournalIdentity{JournalId{"other.journal"}, WriterEpoch{1}};
    });
    CHECK(journal.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(journal, CertificateReason::JournalChanged));

    auto expired_request = base;
    expired_request.candidate_fence.valid_until = 10;
    expired_request.current_fence.valid_until = 10;
    expired_request.current_time = 11;
    const auto expired = evaluate_request(expired_request);
    CHECK(expired.status == CertificateCandidateStatus::NeedsReview);
    CHECK(has_reason(expired, CertificateReason::Expired));

    auto stale_reuse = base;
    stale_reuse.current_fence.last_event_seq += 1;
    const auto stale_eval = evaluate_request(stale_reuse);
    CHECK(!stale_eval.candidate_structurally_valid);
    CHECK(stale_eval.status == CertificateCandidateStatus::NeedsReview);
}

TEST_CASE(R3B3_resource_limit_reasons_capped_and_no_issuance) {
    auto request = make_eval_request(source());
    for (int index = 0; index < 100; ++index) {
        request.reconciliation_result.issues.push_back(
            ReconciliationIssue{EvidenceError::NeedsReview, ReconciliationDomain::Funds,
                                "funds", "synthetic issue", false});
    }
    const auto evaluation = evaluate_request(request);
    CHECK(evaluation.status == CertificateCandidateStatus::NeedsReview);
    CHECK(evaluation.reasons.size() <= std::size_t{64});
    CHECK(!certificate_evaluation_issuable(evaluation));
    CHECK(!evaluation.production_trust_available);
}

TEST_CASE(R3B3_integration_real_r2_to_candidate_not_issuable) {
    const auto root = std::filesystem::temp_directory_path() /
        ("p03_r3b3_" + std::to_string(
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

    auto external_source = source();
    ReconciliationRequest request;
    request.internal = snapshot;
    request.identity = identity;
    request.external = read_source(external_source);
    request.coverage_acceptance =
        ExternalCoverageAcceptance{true, "fake declared scope", EvidenceOrigin::LocalFixture, 1};
    request.audit = make_audit(identity, false);
    request.latch_version = identity.latch_version;
    const auto reconciliation = reconcile(request);
    CHECK(reconciliation.status != ReconciliationStatus::Reconciled);

    CertificateCandidateEvaluationRequest candidate_request;
    candidate_request.candidate_id = "real-r2-candidate";
    candidate_request.candidate_version = "1";
    candidate_request.reconciliation = request;
    candidate_request.reconciliation_result = reconciliation;
    candidate_request.candidate_fence = make_evidence_fence(request);
    candidate_request.current_fence = candidate_request.candidate_fence;
    candidate_request.coverage_consistency = assess_coverage_consistency(
        query_frames_from_read(request.external), fake_read_only_capabilities());
    const auto candidate = evaluate_request(candidate_request);
    CHECK(candidate.status != CertificateCandidateStatus::NotIssuable ||
          !candidate.candidate_structurally_valid);
    CHECK(!candidate.production_trust_available);
    CHECK(!certificate_evaluation_issuable(candidate));

    std::filesystem::remove_all(root);
}




