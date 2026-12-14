#include "test.hpp"
#include "r2b4b_common.hpp"
#include "r3b0_fake_external_source.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/core_replay.hpp"
#include "p03/journal_coordinator.hpp"
#include "p03/r3_external_evidence.hpp"
#include "p03/r3_integration.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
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

AuditIncompleteFact make_audit(const RecoveryIdentityFact& identity) {
    AuditIncompleteFact audit;
    audit.run = identity.run;
    audit.journal = identity.journal;
    audit.account = identity.account;
    audit.day = identity.day;
    audit.contracts = {identity.contract};
    audit.recovery_epoch = identity.recovery_epoch;
    audit.loss_generation = identity.loss_generation;
    audit.latch_version = identity.latch_version;
    return audit;
}

std::string identity_file_text(const fake::FakeConfig& config) {
    std::string text;
    const auto line = [&text](const std::string& key, const std::string& value) {
        text += key + "=" + value + "\n";
    };
    line("schema_version", "1");
    line("journal_id", "p03.journal." + std::to_string(config.instance));
    line("writer_epoch", "1");
    line("run_id", config.run);
    line("instance_id", std::to_string(config.instance));
    line("trading_day", std::to_string(config.day.ymd));
    line("account", config.account);
    line("environment", config.environment);
    line("broker", config.broker);
    line("contract_exchange", config.contract.exchange);
    line("contract_instrument", config.contract.instrument);
    line("contract_universe", "SHFE:rb2701,SHFE:rb2702");
    line("config_id", config.config_id);
    line("config_crc32", std::to_string(config.config_crc32));
    line("config_profile", config.profile);
    line("recovery_epoch", std::to_string(config.recovery_epoch));
    line("loss_generation", std::to_string(config.loss_generation));
    line("latch_version", std::to_string(config.latch_version));
    line("source", config.source);
    line("session", config.session);
    line("session_epoch", std::to_string(config.session_epoch));
    line("source_id", "fixture.expected.identity");
    line("source_version", "1");
    return text;
}

struct TestDir {
    std::filesystem::path root;
    TestDir() {
        static std::size_t serial{};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
            ("p03_r3b3cd_" + std::to_string(stamp) + "_" + std::to_string(++serial));
        std::filesystem::create_directories(root);
    }
    ~TestDir() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};

} // namespace

TEST_CASE(R3B3CD_expected_identity_file_source_isolation_and_trust) {
    TestDir temp;
    const auto source_path = temp.root / "identity.conf";
    const auto journal_path = temp.root / "case.journal";
    const auto config = fake_config();
    {
        std::ofstream out(source_path, std::ios::binary | std::ios::trunc);
        out << identity_file_text(config);
    }
    const auto assessment = load_expected_identity_file(source_path, journal_path);
    CHECK(assessment.loaded);
    CHECK(assessment.source_isolated);
    CHECK(!assessment.production_trust_available);
    CHECK(assessment.expected.provenance == IdentityProvenance::ExternalConfigUnverified);
    CHECK(assessment.contracts.size() == 2);
    CHECK(!assessment.issues.empty());
    CHECK(std::find(assessment.issues.begin(), assessment.issues.end(),
                    IdentitySourceIssue::ProductionTrustUnavailable) != assessment.issues.end());

    ExpectedIdentityRecord record;
    record.identity = assessment.expected;
    record.contracts = assessment.contracts;
    record.source_id = assessment.source_id;
    record.source_version = assessment.source_version;
    const auto observed = source(config).identity();
    CHECK(validate_observed_identity_against_source(observed, record) == EvidenceError::None);

    auto wrong_account = observed;
    wrong_account.account.account = "other";
    CHECK(validate_observed_identity_against_source(wrong_account, record) ==
          EvidenceError::WrongIdentity);

    const auto same_path = load_expected_identity_file(source_path, source_path);
    CHECK(!same_path.loaded);
    CHECK(!same_path.source_isolated);
    CHECK(std::find(same_path.issues.begin(), same_path.issues.end(),
                    IdentitySourceIssue::SourceIsolationViolation) != same_path.issues.end());

    const auto claim_path = temp.root / "claim.conf";
    {
        std::ofstream out(claim_path, std::ios::binary | std::ios::trunc);
        out << identity_file_text(config) << "production_trust_claim=1\n";
    }
    const auto claim = load_expected_identity_file(claim_path, journal_path);
    CHECK(!claim.loaded);
    CHECK(!claim.production_trust_available);
    CHECK(std::find(claim.issues.begin(), claim.issues.end(),
                    IdentitySourceIssue::ProductionTrustClaimRejected) != claim.issues.end());

    const auto missing_path = temp.root / "missing_field.conf";
    {
        std::ofstream out(missing_path, std::ios::binary | std::ios::trunc);
        out << "schema_version=1\n";
    }
    const auto missing = load_expected_identity_file(missing_path, journal_path);
    CHECK(!missing.loaded);
    CHECK(!missing.issues.empty());
}

TEST_CASE(R3B3CD_ctp_sdk_and_source_contract) {
    CHECK(!ctp_sdk_available());
    const auto ctp = ctp_read_only_capabilities();
    const auto ctp_assessment = validate_external_source_contract(ctp);
    CHECK(ctp_assessment.status == ExternalSourceContractStatus::SdkUnavailable);
    CHECK(!ctp_assessment.production_trust_available);
    CHECK(!ctp_assessment.synthetic);

    const auto fake = fake_read_only_capabilities();
    const auto fake_assessment = validate_external_source_contract(fake);
    CHECK(fake_assessment.status == ExternalSourceContractStatus::ValidForSyntheticTest);
    CHECK(fake_assessment.synthetic);
    CHECK(!fake_assessment.production_trust_available);

    auto claimed = fake;
    claimed.production_trusted = true;
    const auto claimed_assessment = validate_external_source_contract(claimed);
    CHECK(claimed_assessment.status != ExternalSourceContractStatus::ValidForSyntheticTest);
    CHECK(!claimed_assessment.production_trust_available);
}

TEST_CASE(R3B3CD_coverage_consistency_fence) {
    const auto read = read_source(source());
    const auto frames = query_frames_from_read(read);
    CHECK(frames.size() == 4);
    const auto consistent = assess_coverage_consistency(frames, fake_read_only_capabilities());
    CHECK(consistent.status == CoverageConsistencyStatus::ConsistentForDeclaredScope);
    CHECK(!consistent.production_trust_available);
    CHECK(consistent.synthetic);
    CHECK(consistent.fence.account == "acct");
    CHECK(consistent.fence.contracts.size() == 1);

    const auto ctp_consistency = assess_coverage_consistency(frames, ctp_read_only_capabilities());
    CHECK(ctp_consistency.status == CoverageConsistencyStatus::CoverageUnknown);
    CHECK(!ctp_consistency.production_trust_available);

    auto disconnected = frames;
    disconnected[1].session_changed = true;
    CHECK(assess_coverage_consistency(disconnected, fake_read_only_capabilities()).status ==
          CoverageConsistencyStatus::SessionChanged);

    auto failed = frames;
    failed[0].end = QueryEndStatus::Failed;
    CHECK(assess_coverage_consistency(failed, fake_read_only_capabilities()).status ==
          CoverageConsistencyStatus::QueryFailed);

    auto partial = frames;
    partial[0].end = QueryEndStatus::Incomplete;
    CHECK(assess_coverage_consistency(partial, fake_read_only_capabilities()).status ==
          CoverageConsistencyStatus::Partial);

    auto mismatched = frames;
    mismatched[1].account = "other";
    CHECK(assess_coverage_consistency(mismatched, fake_read_only_capabilities()).status ==
          CoverageConsistencyStatus::Conflict);

    auto sequence = frames;
    sequence[1].response_sequence = sequence[0].response_sequence;
    CHECK(assess_coverage_consistency(sequence, fake_read_only_capabilities()).status ==
          CoverageConsistencyStatus::Conflict);

    CHECK(assess_coverage_consistency({}, fake_read_only_capabilities()).status ==
          CoverageConsistencyStatus::NotQueried);
}

TEST_CASE(R3B3CD_unknown_send_resolution_contract) {
    const auto external = read_source(source());
    const auto consistency = assess_coverage_consistency(
        query_frames_from_read(external), fake_read_only_capabilities());
    const auto base = read_source(source(fake_config(), fake::FakeScenario::UnknownSend)).unknown_sends.at(0);

    const auto accepted = resolve_unknown_send(base, external, consistency);
    CHECK(accepted.status == UnknownSendResolutionStatus::ResolvedAccepted);
    CHECK(!accepted.retry_permitted);
    CHECK(accepted.resolved());

    auto rejected_external = external;
    rejected_external.orders.front().status = ExternalOrderStatus::Rejected;
    const auto rejected = resolve_unknown_send(base, rejected_external, consistency);
    CHECK(rejected.status == UnknownSendResolutionStatus::ResolvedRejected);
    CHECK(!rejected.retry_permitted);

    auto missing = base;
    missing.order = OrderId{7, 99};
    missing.external_order.reset();
    const auto unresolved = resolve_unknown_send(missing, external, consistency);
    CHECK(unresolved.status == UnknownSendResolutionStatus::Unresolved);
    CHECK(!unresolved.retry_permitted);

    missing.may_have_been_sent = false;
    const auto not_sent = resolve_unknown_send(missing, external, consistency);
    CHECK(not_sent.status == UnknownSendResolutionStatus::ProvenNotSent);
    CHECK(!not_sent.retry_permitted);

    auto incomplete = consistency;
    incomplete.status = CoverageConsistencyStatus::Partial;
    CHECK(resolve_unknown_send(base, external, incomplete).status ==
          UnknownSendResolutionStatus::Unresolved);

    auto duplicate = external;
    duplicate.orders.push_back(duplicate.orders.front());
    CHECK(resolve_unknown_send(base, duplicate, consistency).status ==
          UnknownSendResolutionStatus::Conflict);

    auto cancel = base;
    cancel.kind = UnknownSendKind::Cancel;
    cancel.cancel = CancelActionId{7, 1};
    auto cancel_external = external;
    cancel_external.orders.front().cancel_state = CancelState::Succeeded;
    CHECK(resolve_unknown_send(cancel, cancel_external, consistency).status ==
          UnknownSendResolutionStatus::ResolvedAccepted);
    cancel_external.orders.front().cancel_state = CancelState::Rejected;
    CHECK(resolve_unknown_send(cancel, cancel_external, consistency).status ==
          UnknownSendResolutionStatus::ResolvedRejected);
    cancel_external.orders.front().cancel_state = CancelState::None;
    CHECK(resolve_unknown_send(cancel, cancel_external, consistency).status ==
          UnknownSendResolutionStatus::Unresolved);
}

TEST_CASE(R3B3CD_generation_and_audit_sources) {
    GenerationSourceRecord generation;
    generation.journal = JournalIdentity{JournalId{"p03.journal.7"}, WriterEpoch{1}};
    generation.run = RunId{"1"};
    generation.recovery_epoch = RecoveryEpoch{0};
    generation.source_id = "fixture.generation";
    generation.source_version = "1";
    const auto uninitialized = validate_generation_source(generation);
    CHECK(uninitialized.status == GenerationSourceStatus::Uninitialized);
    CHECK(!uninitialized.production_trust_available);

    generation.recovery_epoch = RecoveryEpoch{1};
    const auto valid = validate_generation_source(generation);
    CHECK(valid.status == GenerationSourceStatus::ValidUnverified);
    CHECK(!valid.production_trust_available);

    ReplayMarkerInfo marker;
    marker.run_id = 1;
    marker.recovery_epoch = 0;
    marker.loss_generation = 0;
    marker.latch_version = 0;
    CHECK(!marker_generation_matches(generation, marker));
    marker.recovery_epoch = 1;
    CHECK(marker_generation_matches(generation, marker));

    AuditSourceRecord audit_record;
    audit_record.audit = make_audit(source().identity());
    audit_record.source_id = "fixture.audit";
    audit_record.source_version = "1";
    const auto audit = validate_audit_source(audit_record);
    CHECK(audit.valid);
    CHECK(!audit.production_trust_available);

    audit_record.source_id.clear();
    CHECK(!validate_audit_source(audit_record).valid);
}

TEST_CASE(R3B3CD_full_integration_chain_synthetic_not_issuable) {
    TestDir temp;
    const auto config = fake_config();
    const auto identity_source = source(config);
    const auto observed = identity_source.identity();
    const auto identity_path = temp.root / "identity.conf";
    const auto journal_path = temp.root / "case.journal";
    {
        std::ofstream out(identity_path, std::ios::binary | std::ios::trunc);
        out << identity_file_text(config);
    }
    const auto assessment = load_expected_identity_file(identity_path, journal_path);
    CHECK(assessment.loaded);
    ExpectedIdentityRecord expected;
    expected.identity = assessment.expected;
    expected.contracts = assessment.contracts;
    expected.source_id = assessment.source_id;
    expected.source_version = assessment.source_version;

    R3IntegrationRequest request;
    request.internal = make_internal(observed, {observed.contract});
    request.observed_identity = observed;
    request.external_query = [identity_source](const ExternalFactRequest&) {
        return response_from(identity_source.query());
    };
    request.external_request = request_for(identity_source);
    request.expected_identity = expected;
    request.coverage_acceptance = ExternalCoverageAcceptance{
        true, "fake declared scope", EvidenceOrigin::LocalFixture, 1};
    request.audit = make_audit(observed);
    request.latch_version = observed.latch_version;
    request.source_capabilities = fake_read_only_capabilities();
    request.provenance = CertificateEvidenceProvenance::SyntheticFake;
    request.synthetic_evidence = true;
    request.current_time = 1;

    const auto result = run_r3_integration(request);
    CHECK(result.source_contract.status == ExternalSourceContractStatus::ValidForSyntheticTest);
    CHECK(result.identity_checked);
    CHECK(result.identity_error == EvidenceError::None);
    CHECK(result.external.status == ExternalFactReadStatus::FactsValidated);
    CHECK(result.coverage.status == CoverageConsistencyStatus::ConsistentForDeclaredScope);
    CHECK(result.reconciliation.status == ReconciliationStatus::Reconciled);
    CHECK(result.candidate.status == CertificateCandidateStatus::NotIssuable);
    CHECK(result.candidate.candidate_structurally_valid);
    CHECK(result.candidate.synthetic_evidence);
    CHECK(!result.candidate.production_trust_available);
    CHECK(!result.production_trust_available);
    CHECK(!certificate_evaluation_issuable(result.candidate));

    auto resolved_unknown = request;
    resolved_unknown.unknown_sends = read_source(source(config, fake::FakeScenario::UnknownSend))
        .unknown_sends;
    const auto resolved_result = run_r3_integration(resolved_unknown);
    CHECK(resolved_result.reconciliation.status == ReconciliationStatus::Reconciled);
    CHECK(resolved_result.unknown_resolutions.size() == 1);
    CHECK(resolved_result.unknown_resolutions.front().status ==
          UnknownSendResolutionStatus::ResolvedAccepted);
    CHECK(resolved_result.candidate.candidate_structurally_valid);
    CHECK(!certificate_evaluation_issuable(resolved_result.candidate));

    auto unresolved_unknown = request;
    unresolved_unknown.unknown_sends = read_source(source(config, fake::FakeScenario::UnknownSend))
        .unknown_sends;
    unresolved_unknown.unknown_sends.front().order = OrderId{7, 99};
    unresolved_unknown.unknown_sends.front().external_order.reset();
    const auto unresolved_result = run_r3_integration(unresolved_unknown);
    CHECK(unresolved_result.reconciliation.status == ReconciliationStatus::NeedsReview);
    CHECK(unresolved_result.candidate.status == CertificateCandidateStatus::NeedsReview);
    CHECK(!unresolved_result.candidate.candidate_structurally_valid);
    CHECK(!certificate_evaluation_issuable(unresolved_result.candidate));

    auto mismatch = request;
    auto wrong_expected = expected;
    wrong_expected.identity.account.account = "other";
    mismatch.expected_identity = wrong_expected;
    const auto mismatch_result = run_r3_integration(mismatch);
    CHECK(mismatch_result.identity_checked);
    CHECK(mismatch_result.identity_error != EvidenceError::None);
    CHECK(mismatch_result.candidate.status == CertificateCandidateStatus::Failed);
    CHECK(!mismatch_result.candidate.candidate_structurally_valid);
    CHECK(!mismatch_result.candidate.production_trust_available);

    auto claimed_trust = request;
    claimed_trust.expected_identity->production_trust_available = true;
    const auto trust_result = run_r3_integration(claimed_trust);
    CHECK(trust_result.identity_error != EvidenceError::None);
    CHECK(!trust_result.candidate.candidate_structurally_valid);
    CHECK(!trust_result.production_trust_available);

    auto ctp = request;
    ctp.source_capabilities = ctp_read_only_capabilities();
    const auto ctp_result = run_r3_integration(ctp);
    CHECK(ctp_result.source_contract.status == ExternalSourceContractStatus::SdkUnavailable);
    CHECK(ctp_result.coverage.status != CoverageConsistencyStatus::ConsistentForDeclaredScope);
    CHECK(ctp_result.candidate.status != CertificateCandidateStatus::NotIssuable);
    CHECK(!ctp_result.candidate.candidate_structurally_valid);
    CHECK(!ctp_result.production_trust_available);

    auto stale = request;
    stale.current_fence = result.candidate.candidate_fence;
    stale.current_fence.last_event_seq += 1;
    const auto stale_result = run_r3_integration(stale);
    CHECK(stale_result.candidate.fence_matches == false ||
          stale_result.candidate.status != CertificateCandidateStatus::NotIssuable);
    CHECK(!stale_result.candidate.candidate_structurally_valid);
    CHECK(!stale_result.candidate.production_trust_available);
}

TEST_CASE(R3B3CD_integration_real_r2_not_issuable) {
    TestDir temp;
    const auto journal = temp.root / "case.journal";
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

    auto fake_source = source();
    R3IntegrationRequest request;
    request.internal = snapshot;
    request.observed_identity = identity;
    request.external_query = [fake_source](const ExternalFactRequest&) {
        return response_from(fake_source.query());
    };
    request.external_request = request_for(fake_source);
    request.coverage_acceptance = ExternalCoverageAcceptance{
        true, "fake declared scope", EvidenceOrigin::LocalFixture, 1};
    request.audit = make_audit(identity);
    request.latch_version = identity.latch_version;
    request.source_capabilities = fake_read_only_capabilities();
    const auto result = run_r3_integration(request);
    CHECK(result.candidate.status != CertificateCandidateStatus::NotIssuable ||
          !result.candidate.candidate_structurally_valid);
    CHECK(!result.candidate.production_trust_available);
    CHECK(!certificate_evaluation_issuable(result.candidate));
}


