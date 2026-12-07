#include "test.hpp"
#include "p03/core_replay.hpp"
#include "p03/business_journal_codec.hpp"
#include "p03/journal_coordinator.hpp"
#include "p03/journal_format.hpp"
#include "p03/journal_scan.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace p03;

namespace {

JournalIdentity identity() { return {{"r2b3b.replay.journal"}, {1}}; }
JournalFileHeader file_header() {
    return {identity().journal, identity().writer_epoch,
            journal_max_record_payload, journal_max_batch_bytes};
}
TradingDay day(int ymd) { return {ymd}; }

CoreConfig sample_config() {
    Contract contract{"rb2701", "RB", "SHFE", "contract.v1", day(20261206),
                      3900, 4100, 1, 1, 10, 1, true};
    TradingCalendar calendar("cal.v1", {{day(20261206), 0, 86400, day(20261206)}});
    PositionAnchor anchor{"acct", "rb2701", day(20261206), 1, "fixture.day.v1", {1, 2, 3, 4}};
    RiskLimits risk;
    risk.max_mark_age = 1'000'000;
    return CoreConfig{1, 1, contract, std::move(calendar), anchor, risk, CapacityLimits{},
                      StrategyId{"fixture.default.strategy"}, TradeEvidenceMode::Fixture};
}

EvidenceStamp stamp() {
    return {EvidenceOrigin::LocalFixture, "fixture.trade", 1, std::uint64_t{5}, true};
}
ObservationMetadata meta() {
    return {"fixture.src", "p03.fixture.v1", "p03.fixture.day.v1", "FIXTURE_UNIT", 1, 2};
}
EvidenceHeader evidence_header(OrderId order) {
    return {order, "acct", day(20261206), stamp()};
}
OrderId oid(std::uint64_t serial) { return {1, serial}; }

BusinessEvent submit_order() {
    SubmitOrder value;
    value.intent = {"acct", "rb2701", day(20261206), Side::Buy, Offset::Open, 4000, 3};
    value.session = {day(20261206), 36000, day(20261206)};
    value.client_id = ClientOrderId{"cli", "c1"};
    value.strategy = StrategyId{"fixture.default.strategy"};
    return value;
}
BusinessEvent reference_mark(Ticks price = 4000) { return ReferenceMark{price}; }
BusinessEvent kill_requested() { return KillRequested{}; }

Trade sample_trade() {
    Trade value;
    value.key = {"acct", day(20261206), "SHFE", "p03.fixture.day.v1", "trade-1"};
    value.order = oid(1);
    value.instrument = "rb2701";
    value.side = Side::Buy;
    value.offset = Offset::Open;
    value.quantity = 2;
    value.price = 4000;
    return value;
}

std::vector<BusinessEvent> all_events() {
    std::vector<BusinessEvent> events;
    events.push_back(submit_order());
    events.push_back(reference_mark());
    events.push_back(WorkingReport{evidence_header(oid(1))});
    events.push_back(CumulativeReport{evidence_header(oid(1)), 2});
    events.push_back(TerminalReport{evidence_header(oid(1)),
                                    TerminalProof{TerminalKind::Filled, 3}});
    events.push_back(TradeReport{sample_trade(), stamp(), Channel::Push});
    events.push_back(RequestCancel{oid(1)});
    events.push_back(CancelReport{evidence_header(oid(1)), {1, 3}, CancelState::Succeeded});
    events.push_back(OrderTimeout{oid(1)});
    events.push_back(kill_requested());
    events.push_back(DayBoundary{day(20261207)});
    ObservePosition position;
    position.observation.day = day(20261206);
    position.observation.observation_id = 9;
    position.observation.reported = {1, 2, 3, 4};
    position.observation.account = "acct";
    position.observation.instrument = "rb2701";
    position.observation.origin = EvidenceOrigin::LocalFixture;
    position.observation.metadata = meta();
    position.observation.shape = "p03.fixture.four-buckets.v1";
    events.push_back(position);
    ObserveSettlement settlement;
    settlement.observation = {day(20261206), 10, 6, "acct",
                              EvidenceOrigin::LocalFixture, meta()};
    events.push_back(settlement);
    ObserveFunds funds;
    funds.observation.account = "acct";
    funds.observation.day = day(20261206);
    funds.observation.position_epoch = 1;
    funds.observation.snapshot_id = 11;
    funds.observation.external_available = 100000;
    funds.observation.origin = EvidenceOrigin::LocalFixture;
    funds.observation.coverage.push_back({{1, 1}, CoverageStatus::Proven, 500, "deduction-1"});
    funds.observation.coverage.push_back({{1, 2}, CoverageStatus::Unknown, 0, ""});
    funds.observation.metadata = meta();
    events.push_back(funds);
    events.push_back(RequestFutureOperation{FutureOperation::SendOrder});
    events.push_back(LocalRuntimeFault{{"acct", {"SHFE", "rb2701"}, day(20261206), 1},
                                       1, {2, 3, 1}});
    return events;
}

std::uint32_t canonical_crc32(const std::string& canonical) {
    return journal_crc32(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(canonical.data()), canonical.size()));
}

std::uint32_t initial_crc(const CoreConfig& config) {
    CoreLoop core(config);
    return canonical_crc32(core.canonical_state());
}

std::vector<std::byte> marker_payload(const CoreConfig& config,
                                      std::uint32_t initial,
                                      std::uint64_t run_id = 1) {
    BusinessRecoveryMarker marker{run_id, config, 1, initial,
                                  business_config_crc32(config), 0, 0, 0};
    auto encoded = encode_business_recovery_marker(marker);
    if (encoded.error != BusinessCodecError::None) {
        throw std::runtime_error("marker encode failed");
    }
    return std::move(encoded.bytes);
}

struct RawJournal {
    JournalFileHeader header{file_header()};
    std::vector<JournalBatch> batches;
    std::uint64_t produced{};
    std::uint64_t next_batch{1};

    void add_single(JournalRecordType type,
                    std::vector<std::byte> payload,
                    std::uint16_t schema = business_journal_schema_version) {
        JournalBatch batch;
        batch.writer = JournalIdentity{header.journal, header.created_writer_epoch};
        batch.batch = JournalBatchNumber{next_batch++};
        batch.previous_last = JournalSequence{produced};
        batch.records.push_back(JournalRecord{type, schema,
                                              JournalSequence{produced + 1},
                                              std::move(payload)});
        ++produced;
        batches.push_back(std::move(batch));
    }

    void add_batch(std::vector<std::pair<JournalRecordType, std::vector<std::byte>>> records) {
        JournalBatch batch;
        batch.writer = JournalIdentity{header.journal, header.created_writer_epoch};
        batch.batch = JournalBatchNumber{next_batch++};
        batch.previous_last = JournalSequence{produced};
        std::uint64_t sequence = produced;
        for (auto& [type, payload] : records) {
            batch.records.push_back(JournalRecord{
                type, business_journal_schema_version, JournalSequence{++sequence},
                std::move(payload)});
        }
        produced = sequence;
        batches.push_back(std::move(batch));
    }

    std::vector<std::byte> encode() const {
        auto bytes = encode_journal_file_header(header);
        for (const auto& batch : batches) {
            auto encoded = encode_journal_batch(batch, header);
            if (encoded.error != JournalFormatError::None) {
                throw std::runtime_error("batch encode failed");
            }
            bytes.insert(bytes.end(), encoded.bytes.begin(), encoded.bytes.end());
        }
        return bytes;
    }
};

struct BuildOptions {
    std::set<std::size_t> digest_events;
    std::set<std::size_t> omit_decision;
    std::function<void(BusinessInput&, std::size_t)> mutate_input;
    std::function<void(BusinessDecision&, std::size_t)> mutate_decision;
    std::function<void(BusinessStateDigest&, std::size_t)> mutate_digest;
};

std::vector<std::byte> build_journal(const CoreConfig& config,
                                     const std::vector<BusinessEvent>& events,
                                     const std::vector<LogicalTime>& times,
                                     const BuildOptions& options = {}) {
    CoreLoop core(config);
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, canonical_crc32(core.canonical_state())));
    for (std::size_t index = 0; index < events.size(); ++index) {
        const LogicalTime logical_time =
            index < times.size() ? times[index] : static_cast<LogicalTime>((index + 1) * 1000);
        BusinessInput input{events[index], logical_time, index + 1};
        if (options.mutate_input) {
            options.mutate_input(input, index);
        }
        auto encoded_input = encode_business_input(input);
        if (encoded_input.error != BusinessCodecError::None) {
            throw std::runtime_error("input encode failed");
        }
        const std::uint64_t input_batch = journal.next_batch;
        const std::uint64_t input_last = journal.produced + 1;
        journal.add_single(JournalRecordType::TxInput, std::move(encoded_input.bytes));

        const StepResult step_result = core.step(events[index], logical_time);
        if (options.omit_decision.count(index) != 0) {
            continue;
        }
        BusinessDecision decision{index + 1, step_result, input_batch, input_last};
        if (options.mutate_decision) {
            options.mutate_decision(decision, index);
        }
        auto encoded_decision = encode_business_decision(decision);
        if (encoded_decision.error != BusinessCodecError::None) {
            throw std::runtime_error("decision encode failed");
        }
        journal.add_single(JournalRecordType::TxDecision, std::move(encoded_decision.bytes));

        if (options.digest_events.count(index) != 0) {
            const auto canonical = core.canonical_state();
            BusinessStateDigest digest;
            digest.through_event_seq = index + 1;
            digest.core_sequence = step_result.core_sequence;
            digest.canonical_size = canonical.size();
            digest.canonical_crc32 = canonical_crc32(canonical);
            digest.config_digest = business_config_crc32(config);
            digest.trading_day = config.anchor.day;
            digest.anchor_epoch = config.anchor.epoch;
            if (options.mutate_digest) {
                options.mutate_digest(digest, index);
            }
            auto encoded_digest = encode_business_state_digest(digest);
            if (encoded_digest.error != BusinessCodecError::None) {
                throw std::runtime_error("digest encode failed");
            }
            journal.add_single(JournalRecordType::StateDigest,
                               std::move(encoded_digest.bytes));
        }
    }
    return journal.encode();
}

std::vector<std::byte> build_journal(const CoreConfig& config,
                                     const std::vector<BusinessEvent>& events,
                                     const BuildOptions& options = {}) {
    return build_journal(config, events, {}, options);
}

std::string expected_canonical(const CoreConfig& config,
                               const std::vector<BusinessEvent>& events,
                               const std::vector<LogicalTime>& times) {
    CoreLoop core(config);
    for (std::size_t index = 0; index < events.size(); ++index) {
        const LogicalTime logical_time =
            index < times.size() ? times[index] : static_cast<LogicalTime>((index + 1) * 1000);
        (void)core.step(events[index], logical_time);
    }
    return core.canonical_state();
}

std::vector<std::byte> read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto end = in.tellg();
    if (end < 0) {
        throw std::runtime_error("journal read failed");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(end));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return bytes;
}

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        static std::size_t serial{};
        const auto stamp_value = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
            ("p03_r2b3b_" + std::to_string(stamp_value) + "_" + std::to_string(++serial));
        std::filesystem::create_directory(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<std::byte> real_journal(const CoreConfig& config,
                                    const std::vector<BusinessEvent>& events,
                                    const std::vector<LogicalTime>& times,
                                    bool require_digest = false) {
    TempDir temp;
    const auto path = temp.path / "replay.journal";
    CoordinatorConfig coordinator_config;
    coordinator_config.require_state_digest_per_step = require_digest;
    JournalCoordinator coordinator(config, coordinator_config);
    if (coordinator.initialize(path) != CoordinatorError::None) {
        throw std::runtime_error("coordinator initialize failed");
    }
    for (std::size_t index = 0; index < events.size(); ++index) {
        const LogicalTime logical_time =
            index < times.size() ? times[index] : static_cast<LogicalTime>((index + 1) * 1000);
        if (coordinator.submit(events[index], logical_time).error != CoordinatorError::None) {
            throw std::runtime_error("coordinator submit failed");
        }
    }
    if (!coordinator.shutdown().ok) {
        throw std::runtime_error("coordinator shutdown failed");
    }
    return read_file(path);
}

std::vector<std::byte> remove_batch(const std::vector<std::byte>& bytes, std::size_t remove_index) {
    const auto header = decode_journal_file_header(bytes);
    if (header.error != JournalFormatError::None) {
        throw std::runtime_error("header decode failed");
    }
    std::vector<std::byte> output(bytes.begin(), bytes.begin() + journal_file_header_size);
    std::size_t offset = journal_file_header_size;
    std::size_t index = 0;
    while (offset < bytes.size()) {
        const auto decoded = decode_journal_batch(
            std::span<const std::byte>(bytes).subspan(offset), header.header);
        if (decoded.error != JournalFormatError::None || decoded.consumed == 0) {
            throw std::runtime_error("batch decode failed");
        }
        if (index != remove_index) {
            output.insert(output.end(), bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                          bytes.begin() + static_cast<std::ptrdiff_t>(offset + decoded.consumed));
        }
        offset += decoded.consumed;
        ++index;
    }
    return output;
}

std::vector<std::byte> truncate_bytes(std::vector<std::byte> bytes, std::size_t count) {
    if (count >= bytes.size()) {
        bytes.clear();
    } else {
        bytes.resize(bytes.size() - count);
    }
    return bytes;
}

void check_no_side_effects(const ReplayResult& result) {
    CHECK(!result.external_effects);
    CHECK(!result.certificate_generated);
    CHECK(!result.dispatch_gate_touched);
}

} // namespace

TEST_CASE(CORE_REPLAY_empty_journal) {
    const auto bytes = encode_journal_file_header(file_header());
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::EmptyJournal);
    CHECK(result.failure == ReplayFailure::MissingMarker);
    CHECK(!result.state_view);
    CHECK(!result.marker.present);
    CHECK_EQ(result.coverage.applied_steps, 0u);
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_marker_only) {
    const auto bytes = real_journal(sample_config(), {}, {});
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::MarkerOnly);
    CHECK(result.failure == ReplayFailure::None);
    CHECK(result.marker.present);
    CHECK(result.marker.config_crc_ok);
    CHECK(result.marker.config_digest_ok);
    CHECK(result.marker.initial_crc_ok);
    CHECK(result.marker.config_constructs_core);
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.coverage.applied_steps, 0u);
    CHECK_EQ(result.state_view->last_event_seq(), 0u);
    CHECK_EQ(result.state_view->canonical_state(),
             expected_canonical(sample_config(), {}, {}));
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_single_transaction_complete) {
    const std::vector<BusinessEvent> events{reference_mark()};
    const auto bytes = real_journal(sample_config(), events, {1000});
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK(result.failure == ReplayFailure::None);
    CHECK(result.coverage.decisions_complete);
    CHECK_EQ(result.coverage.applied_steps, 1u);
    CHECK_EQ(result.coverage.decision_verified, 1u);
    CHECK_EQ(result.coverage.last_verified_event_seq, 1u);
    CHECK(result.uncertainty.digest_absent);
    CHECK(result.uncertainty.reservation_id_unverified);
    CHECK(!result.uncertainty.input_only_tail);
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.state_view->last_event_seq(), 1u);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, {1000}));
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_multi_transaction_complete) {
    const std::vector<BusinessEvent> events{reference_mark(), submit_order(), reference_mark(4001)};
    const std::vector<LogicalTime> times{1000, 1000, 2000};
    const auto bytes = real_journal(sample_config(), events, times);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.applied_steps, 3u);
    CHECK_EQ(result.coverage.decision_verified, 3u);
    CHECK_EQ(result.coverage.last_verified_event_seq, 3u);
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_all_16_business_events) {
    const auto events = all_events();
    std::vector<LogicalTime> times;
    for (std::size_t index = 0; index < events.size(); ++index) {
        times.push_back(static_cast<LogicalTime>((index + 1) * 1000));
    }
    const auto bytes = real_journal(sample_config(), events, times, true);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.applied_steps, 16u);
    CHECK_EQ(result.coverage.decision_verified, 16u);
    CHECK_EQ(result.coverage.digest_verified, 16u);
    CHECK(result.coverage.digest_coverage_complete);
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_reject_blocked_notimplemented) {
    const std::vector<BusinessEvent> events{
        reference_mark(0), kill_requested(),
        RequestFutureOperation{FutureOperation::SendOrder}, reference_mark()};
    const std::vector<LogicalTime> times{1000, 2000, 3000, 4000};
    const auto bytes = build_journal(sample_config(), events, times);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.applied_steps, 4u);
    CHECK_EQ(result.state_view->last_ingress_sequence(), 4u);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_logical_time_preserved_over_journal_order) {
    const std::vector<BusinessEvent> events{reference_mark(), submit_order()};
    const std::vector<LogicalTime> times{2000, 1000};
    const auto bytes = build_journal(sample_config(), events, times);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK(result.state_view != nullptr);
    CHECK(result.state_view->state().orders.empty());
    CHECK_EQ(result.state_view->last_logical_time(), 1000u);
    CHECK(result.state_view->last_core_sequence() == 0u);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
}

TEST_CASE(CORE_REPLAY_same_logical_time_distinct_event_seq) {
    const std::vector<BusinessEvent> events{reference_mark(), reference_mark(4001)};
    const std::vector<LogicalTime> times{1000, 1000};
    const auto bytes = build_journal(sample_config(), events, times);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.applied_steps, 2u);
    CHECK_EQ(result.state_view->last_ingress_sequence(), 2u);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
}

TEST_CASE(CORE_REPLAY_id_determinism) {
    const std::vector<BusinessEvent> events{reference_mark(), submit_order()};
    const std::vector<LogicalTime> times{1000, 1000};
    const auto bytes = build_journal(sample_config(), events, times);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK(result.state_view != nullptr);
    const auto& orders = result.state_view->state().orders;
    CHECK_EQ(orders.size(), 1u);
    CHECK(orders.contains(OrderId{1, sample_config().next_order}));
    CHECK_EQ(result.state_view->last_core_sequence(), 2u);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
}

TEST_CASE(CORE_REPLAY_trade_key_dedup) {
    const std::vector<BusinessEvent> events{
        reference_mark(), submit_order(),
        TradeReport{sample_trade(), stamp(), Channel::Push},
        TradeReport{sample_trade(), stamp(), Channel::Push}, reference_mark()};
    const std::vector<LogicalTime> times{1000, 1000, 2000, 3000, 4000};
    const auto bytes = build_journal(sample_config(), events, times);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.applied_steps, 5u);
    CHECK_EQ(result.state_view->state().executions.records().size(), 1u);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, times));
}

TEST_CASE(CORE_REPLAY_trading_day_boundary) {
    const std::vector<BusinessEvent> events{DayBoundary{day(20261207)}};
    const auto bytes = build_journal(sample_config(), events, {1000});
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK(result.state_view != nullptr);
    CHECK(result.state_view->state().proposed_day.has_value());
    if (result.state_view->state().proposed_day) {
        CHECK_EQ(result.state_view->state().proposed_day->ymd, 20261207);
    }
    CHECK_EQ(result.state_view->config().anchor.day.ymd, 20261206);
    CHECK_EQ(result.state_view->canonical_state(), expected_canonical(sample_config(), events, {1000}));
}

TEST_CASE(CORE_REPLAY_decision_field_mismatch) {
    BuildOptions options;
    options.mutate_decision = [](BusinessDecision& decision, std::size_t) {
        decision.result.core_sequence += 1;
    };
    const auto bytes = build_journal(sample_config(), {reference_mark()}, {1000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DecisionMismatch);
    CHECK(result.diagnostic_only);
    CHECK(!result.state_view);
    CHECK(result.diagnostic_count >= 1);
    if (result.diagnostic_count >= 1) {
        CHECK_EQ(result.diagnostics[0].field, std::string("result.core_sequence"));
    }
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_decision_wrong_input_batch) {
    BuildOptions options;
    options.mutate_decision = [](BusinessDecision& decision, std::size_t) {
        decision.input_batch += 1;
    };
    const auto bytes = build_journal(sample_config(), {reference_mark()}, {1000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DecisionAssociation);
    if (result.diagnostic_count >= 1) {
        CHECK_EQ(result.diagnostics[0].field, std::string("decision.input_batch"));
    }
}

TEST_CASE(CORE_REPLAY_decision_wrong_input_last_sequence) {
    BuildOptions options;
    options.mutate_decision = [](BusinessDecision& decision, std::size_t) {
        decision.input_last_sequence += 1;
    };
    const auto bytes = build_journal(sample_config(), {reference_mark()}, {1000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DecisionAssociation);
    if (result.diagnostic_count >= 1) {
        CHECK_EQ(result.diagnostics[0].field, std::string("decision.input_last_sequence"));
    }
}

TEST_CASE(CORE_REPLAY_event_seq_gap) {
    BuildOptions options;
    options.mutate_input = [](BusinessInput& input, std::size_t index) {
        if (index == 1) {
            input.event_seq = 3;
        }
    };
    const auto bytes = build_journal(sample_config(),
                                     {reference_mark(), reference_mark(4001)},
                                     {1000, 2000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::SequenceGap);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_event_seq_duplicate) {
    BuildOptions options;
    options.mutate_input = [](BusinessInput& input, std::size_t index) {
        if (index == 1) {
            input.event_seq = 1;
        }
    };
    const auto bytes = build_journal(sample_config(),
                                     {reference_mark(), reference_mark(4001)},
                                     {1000, 2000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DuplicateEvent);
}

TEST_CASE(CORE_REPLAY_journal_sequence_gap) {
    const auto bytes = build_journal(sample_config(),
                                     {reference_mark(), reference_mark(4001)},
                                     {1000, 2000});
    auto result = replay_journal_bytes(remove_batch(bytes, 1));
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::JournalScan);
    CHECK(result.tail.scan_status == JournalScanStatus::SequenceGap);
}

TEST_CASE(CORE_REPLAY_multi_record_input_batch_rejected) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    auto first = encode_business_input(BusinessInput{reference_mark(), 1000, 1});
    auto second = encode_business_input(BusinessInput{reference_mark(4001), 2000, 2});
    journal.add_batch({{JournalRecordType::TxInput, std::move(first.bytes)},
                       {JournalRecordType::TxInput, std::move(second.bytes)}});
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::UnsupportedLayout);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_digest_matches) {
    BuildOptions options;
    options.digest_events = {0, 1};
    const auto bytes = build_journal(sample_config(),
                                     {reference_mark(), reference_mark(4001)},
                                     {1000, 2000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.digest_records, 2u);
    CHECK_EQ(result.coverage.digest_verified, 2u);
    CHECK(result.coverage.digest_coverage_complete);
    CHECK(!result.uncertainty.digest_absent);
    CHECK(!result.uncertainty.reservation_id_unverified);
}

TEST_CASE(CORE_REPLAY_digest_crc_mismatch) {
    BuildOptions options;
    options.digest_events = {0};
    options.mutate_digest = [](BusinessStateDigest& digest, std::size_t) {
        digest.canonical_crc32 ^= 1U;
    };
    const auto bytes = build_journal(sample_config(), {reference_mark()}, {1000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DigestMismatch);
    if (result.diagnostic_count >= 1) {
        CHECK_EQ(result.diagnostics[0].field, std::string("digest.canonical_crc32"));
    }
}

TEST_CASE(CORE_REPLAY_digest_core_sequence_semantics) {
    const std::vector<BusinessEvent> events{reference_mark(), reference_mark(0)};
    const std::vector<LogicalTime> times{1000, 2000};
    BuildOptions options;
    options.digest_events = {0, 1};
    const auto bytes = build_journal(sample_config(), events, times, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK_EQ(result.coverage.digest_verified, 2u);

    BuildOptions bad;
    bad.digest_events = {0, 1};
    bad.mutate_digest = [](BusinessStateDigest& digest, std::size_t index) {
        if (index == 1) {
            digest.core_sequence = 1;
        }
    };
    auto bad_result = replay_journal_bytes(
        build_journal(sample_config(), events, times, bad));
    CHECK(bad_result.status == ReplayStatus::Failed);
    CHECK(bad_result.failure == ReplayFailure::DigestMismatch);
    if (bad_result.diagnostic_count >= 1) {
        CHECK_EQ(bad_result.diagnostics[0].field, std::string("digest.core_sequence"));
    }
}

TEST_CASE(CORE_REPLAY_digest_missing_coverage) {
    const auto bytes = build_journal(sample_config(),
                                     {reference_mark(), reference_mark(4001)},
                                     {1000, 2000});
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK(result.uncertainty.digest_absent);
    CHECK_EQ(result.coverage.digest_verified, 0u);
    CHECK(!result.coverage.digest_coverage_complete);
    CHECK(result.uncertainty.reservation_id_unverified);

    BuildOptions mixed;
    mixed.digest_events = {0};
    auto mixed_result = replay_journal_bytes(build_journal(
        sample_config(), {reference_mark(), reference_mark(4001)}, {1000, 2000}, mixed));
    CHECK(mixed_result.status == ReplayStatus::Partial);
    CHECK(mixed_result.uncertainty.digest_coverage_gap);
    CHECK_EQ(mixed_result.coverage.digest_verified, 1u);
    CHECK_EQ(mixed_result.coverage.decision_verified, 2u);
}

TEST_CASE(CORE_REPLAY_digest_policy_require_for_every_event) {
    const std::vector<BusinessEvent> events{reference_mark(), reference_mark(4001)};
    const std::vector<LogicalTime> times{1000, 2000};
    ReplayOptions require_all;
    require_all.digest_policy = DigestPolicy::RequireForEveryEvent;
    auto missing = replay_journal_bytes(
        build_journal(sample_config(), events, times), require_all);
    CHECK(missing.status == ReplayStatus::Failed);
    CHECK(missing.failure == ReplayFailure::DigestCoverageGap);

    BuildOptions options;
    options.digest_events = {0, 1};
    auto present = replay_journal_bytes(
        build_journal(sample_config(), events, times, options), require_all);
    CHECK(present.status == ReplayStatus::Complete);
    CHECK_EQ(present.coverage.digest_verified, 2u);
}

TEST_CASE(CORE_REPLAY_marker_run_id_expected) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config), 7));
    ReplayOptions options;
    options.expected_run_id = 8;
    auto result = replay_journal_bytes(journal.encode(), options);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::IdentityMismatch);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_marker_external_latch_is_not_complete) {
    const auto config = sample_config();
    RawJournal journal;
    BusinessRecoveryMarker marker{1, config, 1, initial_crc(config),
                                  business_config_crc32(config), 3, 2, 3};
    auto encoded = encode_business_recovery_marker(marker);
    journal.add_single(JournalRecordType::RecoveryMarker, std::move(encoded.bytes));
    auto input = encode_business_input(BusinessInput{reference_mark(), 1000, 1});
    journal.add_single(JournalRecordType::TxInput, std::move(input.bytes));
    CoreLoop expected(config);
    const auto step = expected.step(reference_mark(), 1000);
    BusinessDecision decision{1, step, 2, 2};
    auto decision_bytes = encode_business_decision(decision);
    journal.add_single(JournalRecordType::TxDecision, std::move(decision_bytes.bytes));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Partial);
    CHECK(result.uncertainty.marker_external_latch_state_present);
    CHECK(result.state_view != nullptr);
}

TEST_CASE(CORE_REPLAY_input_only_tail_strict) {
    BuildOptions options;
    options.omit_decision = {1};
    const std::vector<BusinessEvent> events{reference_mark(), submit_order()};
    const std::vector<LogicalTime> times{1000, 2000};
    const auto bytes = build_journal(sample_config(), events, times, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Partial);
    CHECK(result.uncertainty.input_only_tail);
    CHECK(result.uncertainty.decision_missing);
    CHECK(!result.uncertainty.input_only_applied);
    CHECK(result.uncertainty.input_may_be_unstepped_or_stepped);
    CHECK(!result.coverage.decisions_complete);
    CHECK_EQ(result.coverage.applied_steps, 1u);
    CHECK_EQ(result.coverage.decision_verified, 1u);
    CHECK_EQ(result.coverage.last_verified_event_seq, 1u);
    CHECK_EQ(result.coverage.last_applied_event_seq, 1u);
    CHECK(result.coverage.unverified_event_range.has_value());
    if (result.coverage.unverified_event_range) {
        CHECK_EQ(result.coverage.unverified_event_range->first, 2u);
        CHECK_EQ(result.coverage.unverified_event_range->second, 2u);
    }
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.state_view->last_event_seq(), 1u);
    CHECK_EQ(result.state_view->canonical_state(),
             expected_canonical(sample_config(), {events[0]}, {times[0]}));
}

TEST_CASE(CORE_REPLAY_input_only_tail_internal_reconstruction) {
    BuildOptions options;
    options.omit_decision = {1};
    const std::vector<BusinessEvent> events{reference_mark(), submit_order()};
    const std::vector<LogicalTime> times{1000, 2000};
    const auto bytes = build_journal(sample_config(), events, times, options);
    ReplayOptions replay_options;
    replay_options.mode = ReplayMode::InternalStateReconstruction;
    auto result = replay_journal_bytes(bytes, replay_options);
    CHECK(result.status == ReplayStatus::Partial);
    CHECK(result.uncertainty.input_only_tail);
    CHECK(result.uncertainty.input_only_applied);
    CHECK(result.uncertainty.decision_missing);
    CHECK(!result.uncertainty.step_outcome_recorded);
    CHECK(result.uncertainty.needs_external_reconciliation);
    CHECK_EQ(result.coverage.applied_steps, 2u);
    CHECK_EQ(result.coverage.decision_verified, 1u);
    CHECK_EQ(result.coverage.last_applied_event_seq, 2u);
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.state_view->last_event_seq(), 2u);
    CHECK_EQ(result.state_view->canonical_state(),
             expected_canonical(sample_config(), events, times));
}

TEST_CASE(CORE_REPLAY_input_only_mid_journal_failed) {
    BuildOptions options;
    options.omit_decision = {1};
    const std::vector<BusinessEvent> events{reference_mark(), submit_order(), reference_mark(4001)};
    const auto bytes = build_journal(sample_config(), events, {1000, 2000, 3000}, options);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DecisionMissing);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_tail_incomplete_partial) {
    BuildOptions options;
    options.digest_events = {0, 1};
    auto bytes = build_journal(sample_config(),
                               {reference_mark(), reference_mark(4001)},
                               {1000, 2000}, options);
    bytes = truncate_bytes(std::move(bytes), 8);
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Partial);
    CHECK(result.uncertainty.tail_incomplete);
    CHECK(result.tail.tail_may_contain_decision);
    CHECK(result.tail.scan_status == JournalScanStatus::TailIncomplete);
    CHECK(result.tail.complete_bytes < result.tail.scanned_bytes);
    CHECK_EQ(result.coverage.decision_verified, 2u);
    CHECK_EQ(result.coverage.applied_steps, 2u);
    CHECK(!result.uncertainty.input_only_tail);
    CHECK(result.state_view != nullptr);
}

TEST_CASE(CORE_REPLAY_marker_config_mismatch_expected) {
    const auto config = sample_config();
    auto bytes = build_journal(config, std::vector<BusinessEvent>{},
                               std::vector<LogicalTime>{});
    CoreConfig expected = config;
    expected.strategy.value = "fixture.other.strategy";
    ReplayOptions options;
    options.expected_config = expected;
    auto result = replay_journal_bytes(bytes, options);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::ConfigMismatch);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_marker_trading_day_mismatch) {
    CoreConfig config = sample_config();
    config.contract.day = day(20261207);
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, 0));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::MarkerConfig);
    CHECK(!result.marker.config_constructs_core);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_marker_config_crc_corrupted) {
    const auto config = sample_config();
    auto payload = marker_payload(config, initial_crc(config));
    payload.back() ^= std::byte{0x01};
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker, std::move(payload));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::MarkerConfig);
    CHECK(!result.state_view);
}

TEST_CASE(CORE_REPLAY_marker_duplicate_layout) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::MarkerLayout);
}

TEST_CASE(CORE_REPLAY_marker_multi_record_layout) {
    const auto config = sample_config();
    RawJournal journal;
    auto input = encode_business_input(BusinessInput{reference_mark(), 1000, 1});
    journal.add_batch({{JournalRecordType::TxInput, std::move(input.bytes)},
                       {JournalRecordType::RecoveryMarker,
                        marker_payload(config, initial_crc(config))}});
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::MarkerLayout);
}

TEST_CASE(CORE_REPLAY_digest_without_decision) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    auto input = encode_business_input(BusinessInput{reference_mark(), 1000, 1});
    journal.add_single(JournalRecordType::TxInput, std::move(input.bytes));
    BusinessStateDigest digest;
    digest.through_event_seq = 1;
    auto encoded = encode_business_state_digest(digest);
    journal.add_single(JournalRecordType::StateDigest, std::move(encoded.bytes));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DigestWithoutDecision);
}

TEST_CASE(CORE_REPLAY_orphan_decision) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    BusinessDecision decision{1, StepResult{}, 2, 2};
    auto encoded = encode_business_decision(decision);
    journal.add_single(JournalRecordType::TxDecision, std::move(encoded.bytes));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DecisionAssociation);
}

TEST_CASE(CORE_REPLAY_unsupported_record_schema) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    auto input = encode_business_input(BusinessInput{reference_mark(), 1000, 1});
    journal.add_single(JournalRecordType::TxInput, std::move(input.bytes), 2);
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::UnsupportedSchema);
}

TEST_CASE(CORE_REPLAY_truncated_business_payload) {
    const auto config = sample_config();
    RawJournal journal;
    journal.add_single(JournalRecordType::RecoveryMarker,
                       marker_payload(config, initial_crc(config)));
    auto input = encode_business_input(BusinessInput{reference_mark(), 1000, 1});
    input.bytes.resize(input.bytes.size() - 4);
    journal.add_single(JournalRecordType::TxInput, std::move(input.bytes));
    auto result = replay_journal_bytes(journal.encode());
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::UnsupportedSchema);
}

TEST_CASE(CORE_REPLAY_identity_and_epoch_mismatch) {
    const auto bytes = real_journal(sample_config(), {reference_mark()}, {1000});
    const auto base = replay_journal_bytes(bytes);
    CHECK(base.status == ReplayStatus::Complete);
    const auto actual_identity = base.journal_identity;
    ReplayOptions wrong_journal;
    wrong_journal.expected_identity =
        JournalIdentity{JournalId{"different.journal"}, actual_identity.writer_epoch};
    auto first = replay_journal_bytes(bytes, wrong_journal);
    CHECK(first.status == ReplayStatus::Failed);
    CHECK(first.failure == ReplayFailure::IdentityMismatch);

    ReplayOptions wrong_epoch;
    wrong_epoch.expected_identity = JournalIdentity{
        actual_identity.journal,
        WriterEpoch{actual_identity.writer_epoch.value + 1}};
    auto second = replay_journal_bytes(bytes, wrong_epoch);
    CHECK(second.status == ReplayStatus::Failed);
    CHECK(second.failure == ReplayFailure::EpochMismatch);
}

TEST_CASE(CORE_REPLAY_allocation_failure) {
    const auto bytes = build_journal(sample_config(), {reference_mark()}, {1000});
    detail::replay_fail_next_allocation_for_test();
    auto failed = replay_journal_bytes(bytes);
    CHECK(failed.status == ReplayStatus::Failed);
    CHECK(failed.failure == ReplayFailure::ResourceFailure);
    CHECK(failed.diagnostic_only);
    CHECK(!failed.state_view);
    auto recovered = replay_journal_bytes(bytes);
    CHECK(recovered.status == ReplayStatus::Complete);
}

TEST_CASE(CORE_REPLAY_zero_external_send_and_no_dispatch_eligibility) {
    const auto bytes = build_journal(sample_config(), {reference_mark(), submit_order()},
                                     {1000, 1000});
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::Complete);
    CHECK(result.state_view != nullptr);
    check_no_side_effects(result);
    CHECK(!result.diagnostic_only);
    CHECK(result.state_view->state().orders.size() == 1u);
}

TEST_CASE(CORE_REPLAY_failure_does_not_pollute_production_state) {
    CoreLoop production(sample_config());
    (void)production.step(reference_mark(), 1000);
    const auto before = production.canonical_state();

    BuildOptions options;
    options.mutate_decision = [](BusinessDecision& decision, std::size_t) {
        decision.result.ingress_sequence += 1;
    };
    auto failed = replay_journal_bytes(
        build_journal(sample_config(), {reference_mark(4001)}, {2000}, options));
    CHECK(failed.status == ReplayStatus::Failed);
    CHECK_EQ(production.canonical_state(), before);

    auto success = replay_journal_bytes(
        build_journal(sample_config(), {reference_mark(4001)}, {2000}));
    CHECK(success.status == ReplayStatus::Complete);
    CHECK_EQ(production.canonical_state(), before);
}

TEST_CASE(CORE_REPLAY_replay_twice_is_deterministic) {
    BuildOptions options;
    options.digest_events = {0, 1};
    const auto bytes = build_journal(sample_config(),
                                     {reference_mark(), submit_order()},
                                     {1000, 2000}, options);
    auto first = replay_journal_bytes(bytes);
    auto second = replay_journal_bytes(bytes);
    CHECK(first.status == second.status);
    CHECK(first.failure == second.failure);
    CHECK_EQ(first.coverage.applied_steps, second.coverage.applied_steps);
    CHECK_EQ(first.coverage.decision_verified, second.coverage.decision_verified);
    CHECK_EQ(first.coverage.digest_verified, second.coverage.digest_verified);
    CHECK_EQ(first.final_canonical_size, second.final_canonical_size);
    CHECK_EQ(first.final_canonical_crc32, second.final_canonical_crc32);
    CHECK(first.state_view != nullptr);
    CHECK(second.state_view != nullptr);
    CHECK_EQ(first.state_view->canonical_state(), second.state_view->canonical_state());
}

TEST_CASE(CORE_REPLAY_digest_require_internal_input_only_failed) {
    BuildOptions build;
    build.omit_decision = {1};
    build.digest_events = {0};
    const std::vector<BusinessEvent> events{reference_mark(), submit_order()};
    const std::vector<LogicalTime> times{1000, 2000};
    const auto bytes = build_journal(sample_config(), events, times, build);
    ReplayOptions options;
    options.mode = ReplayMode::InternalStateReconstruction;
    options.digest_policy = DigestPolicy::RequireForEveryEvent;
    auto result = replay_journal_bytes(bytes, options);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DigestCoverageGap);
    CHECK(result.diagnostic_only);
    CHECK(!result.state_view);
    CHECK_EQ(result.coverage.applied_steps, 2u);
    CHECK_EQ(result.coverage.decision_verified, 1u);
    CHECK_EQ(result.coverage.digest_records, 1u);
    CHECK_EQ(result.coverage.digest_verified, 1u);
    CHECK(result.uncertainty.input_only_tail);
    CHECK(result.uncertainty.input_only_applied);
    CHECK(result.uncertainty.decision_missing);
    CHECK(!result.uncertainty.step_outcome_recorded);
    CHECK(result.uncertainty.digest_coverage_gap);
    CHECK(result.coverage.unverified_event_range.has_value());
    if (result.coverage.unverified_event_range) {
        CHECK_EQ(result.coverage.unverified_event_range->first, 2u);
        CHECK_EQ(result.coverage.unverified_event_range->second, 2u);
    }
    CHECK_EQ(result.diagnostic_count, 1u);
    if (result.diagnostic_count >= 1) {
        CHECK(result.diagnostics[0].failure == ReplayFailure::DigestCoverageGap);
        CHECK_EQ(result.diagnostics[0].event_seq, 2u);
        CHECK_EQ(result.diagnostics[0].field, std::string("digest.coverage"));
    }
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_digest_require_internal_input_only_no_digest_failed) {
    BuildOptions build;
    build.omit_decision = {0};
    const auto bytes = build_journal(sample_config(), {reference_mark()}, {1000}, build);
    ReplayOptions options;
    options.mode = ReplayMode::InternalStateReconstruction;
    options.digest_policy = DigestPolicy::RequireForEveryEvent;
    auto result = replay_journal_bytes(bytes, options);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DigestCoverageGap);
    CHECK(result.diagnostic_only);
    CHECK(!result.state_view);
    CHECK_EQ(result.coverage.applied_steps, 1u);
    CHECK_EQ(result.coverage.decision_verified, 0u);
    CHECK_EQ(result.coverage.digest_records, 0u);
    CHECK_EQ(result.coverage.digest_verified, 0u);
    CHECK(result.uncertainty.digest_absent);
    CHECK(result.uncertainty.input_only_tail);
    CHECK(result.uncertainty.input_only_applied);
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_digest_require_strict_input_only_not_applied_partial) {
    BuildOptions build;
    build.omit_decision = {1};
    build.digest_events = {0};
    const std::vector<BusinessEvent> events{reference_mark(), submit_order()};
    const std::vector<LogicalTime> times{1000, 2000};
    const auto bytes = build_journal(sample_config(), events, times, build);
    ReplayOptions options;
    options.digest_policy = DigestPolicy::RequireForEveryEvent;
    auto result = replay_journal_bytes(bytes, options);
    CHECK(result.status == ReplayStatus::Partial);
    CHECK(result.failure == ReplayFailure::None);
    CHECK(!result.diagnostic_only);
    CHECK(result.state_view != nullptr);
    CHECK_EQ(result.coverage.applied_steps, 1u);
    CHECK_EQ(result.coverage.decision_verified, 1u);
    CHECK_EQ(result.coverage.digest_verified, 1u);
    CHECK(result.uncertainty.input_only_tail);
    CHECK(!result.uncertainty.input_only_applied);
    CHECK(!result.coverage.decisions_complete);
    CHECK(!result.uncertainty.digest_coverage_gap);
    if (result.state_view) {
        CHECK_EQ(result.state_view->last_event_seq(), 1u);
    }
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_tail_incomplete_digest_gap_failed_priority) {
    BuildOptions build;
    build.digest_events = {0};
    const std::vector<BusinessEvent> events{
        reference_mark(), reference_mark(4001), reference_mark(4002)};
    const std::vector<LogicalTime> times{1000, 2000, 3000};
    auto bytes = build_journal(sample_config(), events, times, build);
    bytes = remove_batch(bytes, 7);
    bytes = truncate_bytes(std::move(bytes), 8);
    ReplayOptions options;
    options.digest_policy = DigestPolicy::RequireForEveryEvent;
    auto result = replay_journal_bytes(bytes, options);
    CHECK(result.status == ReplayStatus::Failed);
    CHECK(result.failure == ReplayFailure::DigestCoverageGap);
    CHECK(result.diagnostic_only);
    CHECK(!result.state_view);
    CHECK(result.tail.scan_status == JournalScanStatus::TailIncomplete);
    CHECK(result.uncertainty.tail_incomplete);
    CHECK(result.tail.tail_may_contain_decision);
    CHECK_EQ(result.coverage.applied_steps, 2u);
    CHECK_EQ(result.coverage.decision_verified, 2u);
    CHECK_EQ(result.coverage.digest_records, 1u);
    CHECK_EQ(result.coverage.digest_verified, 1u);
    CHECK(result.uncertainty.digest_coverage_gap);
    check_no_side_effects(result);
}

TEST_CASE(CORE_REPLAY_decisions_complete_marker_only_vacuous) {
    const auto bytes = real_journal(sample_config(), {}, {});
    auto result = replay_journal_bytes(bytes);
    CHECK(result.status == ReplayStatus::MarkerOnly);
    CHECK_EQ(result.coverage.input_records, 0u);
    CHECK_EQ(result.coverage.decision_verified, 0u);
    CHECK(result.coverage.decisions_complete);
    CHECK(!result.uncertainty.input_only_tail);
    CHECK(result.state_view != nullptr);
    check_no_side_effects(result);
}
